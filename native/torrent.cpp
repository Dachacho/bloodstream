#include "torrent.h"

#include <libtorrent/alert_types.hpp>
#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/download_priority.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_status.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "scheduler.h"

namespace {

constexpr auto kMetadataTimeout = std::chrono::seconds(30);
constexpr int64_t kMaxTorrentFileBytes = 32 * 1024 * 1024;
constexpr int kMaxCachedPieces = 4;
constexpr int64_t kMaxCachedPieceBytes = 32 * 1024 * 1024;

bool isValidInterface(std::string const& iface) {
    if (iface.empty()) return true;
    for (char c : iface) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == ':'
            || c == '-';
        if (!ok) return false;
    }
    return true;
}

int rateLimitBytes(uint64_t kbps) {
    const uint64_t max_bytes = static_cast<uint64_t>(std::numeric_limits<int>::max());
    if (kbps > max_bytes / 1024) return std::numeric_limits<int>::max();
    return static_cast<int>(kbps * 1024);
}

std::string hexBytes(char const* data, size_t n) {
    static char const* digits = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(data[i]);
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 0x0f]);
    }
    return out;
}

std::string subdirForInfoHash(lt::info_hash_t const& ih) {
    if (ih.has_v1()) return hexBytes(ih.v1.data(), 20);
    if (ih.has_v2()) return hexBytes(ih.v2.data(), 32);
    return {};
}

bool isHexName(std::string const& s) {
    if (s.size() != 40 && s.size() != 64) return false;
    for (char c : s) {
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

std::filesystem::path prepareCacheRoot(std::string const& cache) {
    if (cache.empty()) throw std::runtime_error("torrent cache directory is empty");

    std::error_code ec;
    std::filesystem::path p(cache);
    if (p.is_relative()) p = std::filesystem::absolute(p, ec);
    if (ec) throw std::runtime_error("cannot resolve torrent cache directory: " + ec.message());
    p = p.lexically_normal();
    if (p.empty() || p == p.root_path()) {
        throw std::runtime_error("torrent cache directory must not be the filesystem root");
    }

    struct stat st{};
    if (::lstat(p.c_str(), &st) == 0) {
        if (S_ISLNK(st.st_mode)) throw std::runtime_error("torrent cache directory is a symlink");
        if (!S_ISDIR(st.st_mode)) throw std::runtime_error("torrent cache path is not a directory");
    } else if (errno == ENOENT) {
        std::filesystem::create_directories(p, ec);
        if (ec) throw std::runtime_error("cannot create torrent cache directory: " + ec.message());
        if (::lstat(p.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
            throw std::runtime_error("torrent cache directory is not a safe directory");
        }
    } else {
        throw std::runtime_error(std::string("cannot access torrent cache directory: ") + std::strerror(errno));
    }
    return p;
}

std::filesystem::path ensureIsolatedDir(std::filesystem::path const& root, std::string const& name) {
    if (!isHexName(name)) throw std::runtime_error("invalid torrent cache isolation name");
    std::filesystem::path dir = root / name;

    struct stat st{};
    if (::lstat(dir.c_str(), &st) == 0) {
        if (S_ISLNK(st.st_mode)) throw std::runtime_error("torrent cache directory is a symlink: " + dir.string());
        if (!S_ISDIR(st.st_mode)) throw std::runtime_error("torrent cache path is not a directory: " + dir.string());
        return dir;
    }
    if (errno != ENOENT) {
        throw std::runtime_error("cannot inspect torrent cache directory: " + std::string(std::strerror(errno)));
    }
    if (::mkdir(dir.c_str(), 0700) != 0) {
        throw std::runtime_error("cannot create torrent cache directory: " + std::string(std::strerror(errno)));
    }
    if (::lstat(dir.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        throw std::runtime_error("created torrent cache directory is not safe");
    }
    return dir;
}

uint32_t classify(lt::file_storage const& fs, lt::file_index_t index) {
    const auto path = fs.file_path(index);
    const auto kind = bs_classify(reinterpret_cast<const uint8_t*>(path.data()), path.size());
    if (!kind || (fs.file_flags(index) & lt::file_storage::flag_symlink))
        throw std::runtime_error("torrent contains an unsafe file path");
    return kind;
}

// Verifies that any existing path components below root are ordinary
// directories ending in a regular file (never a symlink or special file).
void checkExistingPathSafe(std::filesystem::path const& root, std::filesystem::path const& file) {
    std::filesystem::path cur = root;
    for (auto it = file.begin(); it != file.end(); ++it) {
        cur /= *it;
        struct stat st{};
        if (::lstat(cur.c_str(), &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                throw std::runtime_error("unsafe symlink in torrent cache path: " + cur.string());
            }
            if (std::next(it) == file.end()) {
                if (!S_ISREG(st.st_mode) || st.st_nlink > 1) {
                    throw std::runtime_error("torrent cache target is not a regular file: " + cur.string());
                }
            } else if (!S_ISDIR(st.st_mode)) {
                throw std::runtime_error("torrent cache path component is not a directory: " + cur.string());
            }
        } else if (errno == ENOENT) {
            break;
        } else {
            throw std::runtime_error("cannot inspect torrent cache path: " + std::string(std::strerror(errno)));
        }
    }
}

} // namespace

class Torrent::Impl {
public:
    Impl(std::string const& source, std::string const& cache, int file_index,
        uint64_t max_dl_kbps, uint64_t max_ul_kbps, std::string const& net_interface);
    ~Impl();

    int64_t size() const { return file_size_; }
    std::atomic<uint64_t> playback_rate{0};
    int64_t read(char* dst, int64_t count);
    int64_t seek(int64_t offset);
    void cancel();
    std::string stats() const;

private:
    void setFailed(std::string const& msg);
    std::string errorString() const;
    void drainAlerts();
    void waitForMetadata();
    void validateThenSelect(std::shared_ptr<const lt::torrent_info> const& ti, int file_index);
    void updateWindow(int64_t cur, uint64_t gen, bool force);
    int targetWindowPieces(int64_t down_rate) const;
    int deadlineForPiece(int64_t piece, int64_t cur) const;
    bool fetchPiece(int64_t piece, uint64_t gen);
    void cachePendingPiece(int64_t piece);

    mutable std::unique_ptr<lt::session> session_;
    mutable lt::torrent_handle handle_;
    std::filesystem::path save_dir_;

    int64_t file_size_ = 0;
    int64_t file_offset_ = 0;
    int64_t first_piece_ = 0;
    int64_t last_piece_ = -1;
    int piece_length_ = 0;

    mutable std::mutex read_mutex_;
    mutable std::mutex pos_mutex_;
    mutable std::mutex deadline_mutex_;
    std::atomic<int64_t> pos_{0};
    std::atomic<uint64_t> seek_gen_{0};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> failed_{false};
    mutable std::mutex err_mutex_;
    std::string error_msg_;

    std::vector<int64_t> scheduled_pieces_;
    int64_t last_window_first_ = -1;
    int64_t last_window_last_ = -1;

    // Only touched while read_mutex_ is held (or during construction).
    std::map<int64_t, std::vector<char>> piece_cache_;
    std::deque<int64_t> piece_lru_;
    int64_t cached_piece_bytes_ = 0;
    int64_t pending_piece_ = -1;
    bool pending_ready_ = false;
    bool pending_error_ = false;
    std::vector<char> pending_data_;
};

Torrent::Impl::Impl(std::string const& source, std::string const& cache, int file_index,
    uint64_t max_dl_kbps, uint64_t max_ul_kbps, std::string const& net_interface) {
    if (!isValidInterface(net_interface)) {
        throw std::runtime_error("invalid network interface name: " + net_interface
            + " (allowed: letters, digits, . _ : -)");
    }
    std::filesystem::path cache_root = prepareCacheRoot(cache);

    lt::settings_pack sp;
    sp.set_int(lt::settings_pack::alert_mask,
        static_cast<int>(static_cast<std::uint32_t>(lt::alert_category::error
            | lt::alert_category::storage | lt::alert_category::status)));
    sp.set_int(lt::settings_pack::alert_queue_size, 4096);
    sp.set_bool(lt::settings_pack::enable_dht, false);
    sp.set_bool(lt::settings_pack::enable_lsd, false);
    sp.set_bool(lt::settings_pack::enable_upnp, false);
    sp.set_bool(lt::settings_pack::enable_natpmp, false);
    sp.set_str(lt::settings_pack::listen_interfaces, "0.0.0.0:0");
    sp.set_bool(lt::settings_pack::allow_multiple_connections_per_ip, true);
    // Keep peer connections alive when our small streaming window is fully
    // buffered (libtorrent considers that "finished" and otherwise drops seeds).
    sp.set_bool(lt::settings_pack::close_redundant_connections, false);
    sp.set_int(lt::settings_pack::connections_limit, 200);
    if (max_dl_kbps > 0) {
        sp.set_int(lt::settings_pack::download_rate_limit, rateLimitBytes(max_dl_kbps));
    }
    if (max_ul_kbps > 0) {
        sp.set_int(lt::settings_pack::upload_rate_limit, rateLimitBytes(max_ul_kbps));
    }
    if (!net_interface.empty()) {
        sp.set_str(lt::settings_pack::outgoing_interfaces, net_interface);
        // listen_interfaces pairs a device/IP with a port; bracket IPv6
        // literals (which contain colons) per libtorrent's documented format.
        std::string listen = net_interface.find(':') != std::string::npos
            ? "[" + net_interface + "]:0"
            : net_interface + ":0";
        sp.set_str(lt::settings_pack::listen_interfaces, listen);
    }

    lt::add_torrent_params atp;
    const bool is_magnet = source.rfind("magnet:", 0) == 0;
    if (is_magnet) {
        lt::error_code ec;
        lt::parse_magnet_uri(source, atp, ec);
        if (ec) throw std::runtime_error("invalid magnet URI: " + ec.message());
        // Trackerless magnets need peer discovery. Explicit peer hints keep
        // private/loopback transfers off the public DHT.
        if (atp.trackers.empty() && atp.peers.empty()) sp.set_bool(lt::settings_pack::enable_dht, true);
        std::string dir_name = subdirForInfoHash(atp.info_hashes);
        if (dir_name.empty()) throw std::runtime_error("magnet URI is missing an info hash");
        save_dir_ = ensureIsolatedDir(cache_root, dir_name);
        atp.save_path = save_dir_.string();
    } else {
        lt::error_code ec;
        lt::load_torrent_limits limits;
        limits.max_buffer_size = static_cast<int>(kMaxTorrentFileBytes);
        atp = lt::load_torrent_buffer(lt::span<char const>(source.data(),
            static_cast<std::ptrdiff_t>(source.size())), ec, limits);
        if (ec) throw std::runtime_error("invalid torrent file: " + ec.message());
        if (!atp.ti) throw std::runtime_error("invalid torrent file: missing info dictionary");

        // Validate every torrent path before libtorrent can create anything.
        lt::file_storage const& fs = atp.ti->layout();
        const int n = fs.num_files();
        if (n <= 0) throw std::runtime_error("torrent contains no files");
        for (int i = 0; i < n; ++i) {
            classify(fs, lt::file_index_t(i));
        }

        std::string dir_name = subdirForInfoHash(atp.ti->info_hashes());
        if (dir_name.empty()) dir_name = subdirForInfoHash(atp.info_hashes);
        if (dir_name.empty()) throw std::runtime_error("torrent is missing an info hash");
        save_dir_ = ensureIsolatedDir(cache_root, dir_name);
        atp.save_path = save_dir_.string();
    }

    session_ = std::make_unique<lt::session>(lt::session_params(sp));
    atp.flags &= ~(lt::torrent_flags::auto_managed | lt::torrent_flags::paused);
    atp.flags |= lt::torrent_flags::upload_mode;
    handle_ = session_->add_torrent(std::move(atp));
    if (!handle_.is_valid()) throw std::runtime_error("failed to add torrent to session");

    waitForMetadata();

    auto ti = handle_.torrent_file();
    if (!ti) throw std::runtime_error("torrent metadata is unavailable");
    validateThenSelect(ti, file_index);

    // Nothing downloads eagerly: only the initial playback window is wanted.
    // Set all priorities in one call so the torrent never passes through an
    // all-filtered "finished" state (which would drop peers).
    std::vector<lt::download_priority_t> piece_prios(
        static_cast<size_t>(std::max(0, ti->num_pieces())), lt::dont_download);
    if (file_size_ > 0 && piece_length_ > 0) {
        const int64_t first = file_offset_ / piece_length_;
        const int want = targetWindowPieces(0);
        const int64_t last = std::min<int64_t>(last_piece_, first + want - 1);
        for (int64_t p = first; p <= last && p < static_cast<int64_t>(piece_prios.size()); ++p) {
            if (p >= 0) piece_prios[static_cast<size_t>(p)] = lt::default_priority;
        }
    }
    handle_.prioritize_pieces(piece_prios);
    handle_.unset_flags(lt::torrent_flags::upload_mode);
    updateWindow(0, 0, true);
}

Torrent::Impl::~Impl() {
    cancel();
    {
        std::lock_guard<std::mutex> lk(read_mutex_);
    }
    try {
        if (session_ && handle_.is_valid()) {
            session_->remove_torrent(handle_);
        }
    } catch (...) {
    }
    handle_ = lt::torrent_handle();
    session_.reset();
}

void Torrent::Impl::setFailed(std::string const& msg) {
    std::lock_guard<std::mutex> lk(err_mutex_);
    if (!failed_.load()) {
        error_msg_ = msg;
        failed_.store(true);
    }
}

std::string Torrent::Impl::errorString() const {
    std::lock_guard<std::mutex> lk(err_mutex_);
    return error_msg_.empty() ? std::string("torrent error") : error_msg_;
}

void Torrent::Impl::drainAlerts() {
    if (!session_) return;
    std::vector<lt::alert*> alerts;
    session_->pop_alerts(&alerts);
    for (lt::alert* a : alerts) {
        if (auto* rp = lt::alert_cast<lt::read_piece_alert>(a)) {
            if (pending_piece_ >= 0 && static_cast<int>(rp->piece) == static_cast<int>(pending_piece_)) {
                if (rp->error) {
                    pending_error_ = true;
                } else if (rp->buffer && rp->size > 0) {
                    pending_data_.assign(rp->buffer.get(), rp->buffer.get() + rp->size);
                    pending_ready_ = true;
                } else {
                    pending_error_ = true;
                }
            }
        } else if (auto* at = lt::alert_cast<lt::add_torrent_alert>(a)) {
            if (at->error) setFailed("cannot add torrent: " + at->error.message());
        } else if (auto* fe = lt::alert_cast<lt::file_error_alert>(a)) {
            setFailed("disk error: " + fe->message());
        } else if (auto* te = lt::alert_cast<lt::torrent_error_alert>(a)) {
            setFailed("torrent error: " + te->message());
        } else if (lt::alert_cast<lt::torrent_removed_alert>(a)) {
            setFailed("torrent was removed from the session");
        }
    }
}

void Torrent::Impl::waitForMetadata() {
    const auto deadline = std::chrono::steady_clock::now() + kMetadataTimeout;
    while (true) {
        if (cancelled_.load()) throw std::runtime_error("torrent cancelled");
        drainAlerts();
        if (failed_.load()) throw std::runtime_error(errorString());
        if (!handle_.is_valid()) throw std::runtime_error("torrent handle became invalid");

        lt::torrent_status st = handle_.status();
        if (st.has_metadata) return;
        if (st.errc) throw std::runtime_error("torrent error: " + st.errc.message());

        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) throw std::runtime_error("timed out waiting for torrent metadata");
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        auto wait_ms = std::min<int64_t>(100, std::max<int64_t>(1, remaining.count()));
        session_->wait_for_alert(std::chrono::milliseconds(wait_ms));
    }
}

void Torrent::Impl::validateThenSelect(std::shared_ptr<const lt::torrent_info> const& ti, int file_index) {
    lt::file_storage const& fs = ti->layout();
    const int n = fs.num_files();
    if (n <= 0) throw std::runtime_error("torrent contains no files");

    // Validate every path and reject existing symlinks or special files.
    int chosen = file_index;
    uint32_t best = 0;
    int64_t largest = -1;
    for (int i = 0; i < n; ++i) {
        const lt::file_index_t index(i);
        auto kind = classify(fs, index);
        checkExistingPathSafe(save_dir_, fs.file_path(index));
        const auto size = fs.file_size(index);
        if (file_index == -1 && !fs.pad_file_at(index) &&
            (kind > best || (kind == best && size > largest))) {
            chosen = i;
            best = kind;
            largest = size;
        }
    }
    if (chosen < 0 || chosen >= n || fs.pad_file_at(lt::file_index_t(chosen)))
        throw std::runtime_error("torrent file index out of range");

    file_size_ = fs.file_size(lt::file_index_t(chosen));
    file_offset_ = fs.file_offset(lt::file_index_t(chosen));
    piece_length_ = ti->piece_length();
    if (file_size_ < 0 || file_offset_ < 0 || piece_length_ <= 0) {
        throw std::runtime_error("torrent metadata has invalid sizes");
    }
    if (file_size_ == 0) {
        first_piece_ = 0;
        last_piece_ = -1;
    } else {
        first_piece_ = (file_offset_ + 0) / piece_length_;
        last_piece_ = (file_offset_ + file_size_ - 1) / piece_length_;
    }
}

int Torrent::Impl::targetWindowPieces(int64_t down_rate) const {
    return std::max(1, static_cast<int>(bs_window(playback_rate.load(), std::max<int64_t>(0,down_rate), piece_length_)));
}

int Torrent::Impl::deadlineForPiece(int64_t piece, int64_t cur) const {
    int64_t piece_abs_start = piece * static_cast<int64_t>(piece_length_);
    int64_t cur_abs = file_offset_ + cur;
    int64_t ahead = piece_abs_start - cur_abs;
    return bs_deadline(std::max<int64_t>(0,ahead), playback_rate.load());
}

void Torrent::Impl::updateWindow(int64_t cur, uint64_t gen, bool force) {
    std::lock_guard<std::mutex> dl(deadline_mutex_);
    if (!handle_.is_valid()) return;
    if (gen != seek_gen_.load()) return;
    if (cancelled_.load()) return;

    if (cur < 0) cur = 0;
    if (cur > file_size_) cur = file_size_;

    if (piece_length_ <= 0 || file_size_ <= 0 || cur >= file_size_) {
        for (int64_t p : scheduled_pieces_) {
            const lt::piece_index_t pidx(static_cast<int>(p));
            handle_.reset_piece_deadline(pidx);
            handle_.piece_priority(pidx, lt::dont_download);
        }
        scheduled_pieces_.clear();
        last_window_first_ = -1;
        last_window_last_ = -1;
        return;
    }

    const int64_t abs_start = file_offset_ + cur;
    const int64_t first = abs_start / piece_length_;
    const int64_t end_piece = last_piece_;
    int64_t down_rate = 0;
    try {
        down_rate = handle_.status().download_payload_rate;
    } catch (...) {
        down_rate = 0;
    }
    const int want = targetWindowPieces(down_rate);
    int64_t last = std::min<int64_t>(end_piece, first + want - 1);
    if (last < first) last = first;

    if (!force && first == last_window_first_ && last == last_window_last_) return;

    std::vector<int64_t> desired;
    desired.reserve(static_cast<size_t>(last - first + 1));
    for (int64_t p = first; p <= last; ++p) desired.push_back(p);

    // Prioritize new pieces *before* clearing pieces that left the window.
    // If the old window was fully downloaded, clearing it first would make
    // libtorrent enter the "finished" (filtered) state and drop peers.
    std::vector<int64_t> new_scheduled;
    new_scheduled.reserve(desired.size());
    for (int64_t p : desired) {
        bool was_scheduled = !force
            && std::find(scheduled_pieces_.begin(), scheduled_pieces_.end(), p) != scheduled_pieces_.end();
        const lt::piece_index_t pidx(static_cast<int>(p));
        if (handle_.have_piece(pidx)) continue;
        if (!was_scheduled || force) {
            int ms = deadlineForPiece(p, cur);
            handle_.piece_priority(pidx, lt::default_priority);
            handle_.set_piece_deadline(pidx, ms);
        }
        new_scheduled.push_back(p);
    }

    for (int64_t old : scheduled_pieces_) {
        if (std::find(desired.begin(), desired.end(), old) == desired.end()) {
            const lt::piece_index_t oldidx(static_cast<int>(old));
            handle_.reset_piece_deadline(oldidx);
            handle_.piece_priority(oldidx, lt::dont_download);
        }
    }
    scheduled_pieces_ = std::move(new_scheduled);
    last_window_first_ = first;
    last_window_last_ = last;
}

void Torrent::Impl::cachePendingPiece(int64_t piece) {
    // Evict least-recently-used pieces to keep memory bounded.
    while (!piece_lru_.empty()
        && (static_cast<int>(piece_cache_.size()) >= kMaxCachedPieces
            || cached_piece_bytes_ + static_cast<int64_t>(pending_data_.size()) > kMaxCachedPieceBytes)) {
        int64_t old = piece_lru_.front();
        piece_lru_.pop_front();
        auto it = piece_cache_.find(old);
        if (it != piece_cache_.end()) {
            cached_piece_bytes_ -= static_cast<int64_t>(it->second.size());
            piece_cache_.erase(it);
        }
    }
    auto res = piece_cache_.emplace(piece, std::move(pending_data_));
    if (res.second) {
        pending_data_.clear();
        cached_piece_bytes_ += static_cast<int64_t>(res.first->second.size());
        piece_lru_.push_back(piece);
    }
}

bool Torrent::Impl::fetchPiece(int64_t piece, uint64_t gen) {
    pending_piece_ = piece;
    pending_ready_ = false;
    pending_error_ = false;
    pending_data_.clear();
    bool requested = false;
    const lt::piece_index_t pidx(static_cast<int>(piece));

    while (!cancelled_.load() && !failed_.load() && seek_gen_.load() == gen) {
        if (!requested && handle_.is_valid() && handle_.have_piece(pidx)) {
            handle_.read_piece(pidx);
            requested = true;
        }
        if (requested) {
            if (pending_error_) {
                setFailed("failed to read verified piece from disk");
                pending_piece_ = -1;
                pending_ready_ = false;
                pending_error_ = false;
                return false;
            }
            if (pending_ready_) {
                pending_piece_ = -1;
                pending_ready_ = false;
                cachePendingPiece(piece);
                return true;
            }
        }
        if (!handle_.is_valid()) {
            setFailed("torrent handle became invalid");
            pending_piece_ = -1;
            return false;
        }
        session_->wait_for_alert(std::chrono::milliseconds(100));
        drainAlerts();
    }
    pending_piece_ = -1;
    pending_ready_ = false;
    pending_error_ = false;
    pending_data_.clear();
    return false;
}

int64_t Torrent::Impl::read(char* dst, int64_t count) {
    if (dst == nullptr || count < 0) return -1;
    if (count == 0) return 0;

    std::lock_guard<std::mutex> lk(read_mutex_);
    if (cancelled_.load() || failed_.load()) return -1;
    if (!handle_.is_valid()) return -1;

    uint64_t gen = 0;
    int64_t cur = 0;
    {
        std::lock_guard<std::mutex> pl(pos_mutex_);
        gen = seek_gen_.load();
        cur = pos_.load();
    }
    if (cur < 0) cur = 0;
    if (cur >= file_size_) return 0;
    if (piece_length_ <= 0) return -1;

    const int64_t want = std::min<int64_t>(count, file_size_ - cur);
    updateWindow(cur, gen, false);

    int64_t done = 0;
    while (done < want) {
        if (cancelled_.load() || failed_.load()) return -1;
        if (seek_gen_.load() != gen) return -1;

        const int64_t fpos = cur + done;
        const int64_t abs = file_offset_ + fpos;
        const int64_t piece = abs / piece_length_;
        const int64_t piece_end_abs = (piece + 1) * piece_length_;
        const int64_t chunk = std::min<int64_t>(want - done, piece_end_abs - abs);
        if (chunk <= 0) return -1;

        auto it = piece_cache_.find(piece);
        if (it == piece_cache_.end()) {
            if (!fetchPiece(piece, gen)) return -1;
            it = piece_cache_.find(piece);
            if (it == piece_cache_.end()) return -1;
        }

        const int64_t piece_off = abs % piece_length_;
        if (piece_off < 0 || piece_off + chunk > static_cast<int64_t>(it->second.size())) {
            setFailed("verified piece data has unexpected size");
            return -1;
        }
        std::memcpy(dst + done, it->second.data() + piece_off, static_cast<size_t>(chunk));
        done += chunk;

        // Touch LRU entry.
        for (auto lit = piece_lru_.begin(); lit != piece_lru_.end(); ++lit) {
            if (*lit == piece) {
                piece_lru_.erase(lit);
                piece_lru_.push_back(piece);
                break;
            }
        }
        updateWindow(cur + done, gen, false);
    }

    {
        std::lock_guard<std::mutex> pl(pos_mutex_);
        if (seek_gen_.load() != gen) return -1;
        pos_.store(cur + done);
    }
    return done;
}

int64_t Torrent::Impl::seek(int64_t offset) {
    if (offset < 0) return -1;
    if (offset > file_size_) offset = file_size_;
    if (cancelled_.load()) return -1;

    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> pl(pos_mutex_);
        pos_.store(offset);
        gen = seek_gen_.fetch_add(1) + 1;
    }
    updateWindow(offset, gen, true);
    return offset;
}

void Torrent::Impl::cancel() {
    cancelled_.store(true);
}

std::string Torrent::Impl::stats() const {
    int64_t down_rate = 0;
    int64_t up_rate = 0;
    int peers = 0;
    bool has_metadata = false;
    bool status_ok = false;
    if (handle_.is_valid()) {
        try {
            lt::torrent_status st = handle_.status();
            down_rate = st.download_payload_rate;
            up_rate = st.upload_payload_rate;
            peers = st.num_peers;
            has_metadata = st.has_metadata;
            status_ok = true;
        } catch (...) {
        }
    }

    int64_t buffer = 0;
    int64_t target_bytes = 0;
    const int64_t cur = pos_.load();
    if (handle_.is_valid() && piece_length_ > 0 && cur >= 0 && cur < file_size_) {
        const int64_t abs = file_offset_ + cur;
        const int64_t first = abs / piece_length_;
        const int want = targetWindowPieces(down_rate);
        const int64_t limit = std::min<int64_t>(last_piece_, first + want - 1);
        for (int64_t p = first; p <= limit; ++p) {
            if (!handle_.have_piece(lt::piece_index_t(static_cast<int>(p)))) break;
            const int64_t p_start = p * static_cast<int64_t>(piece_length_);
            const int64_t p_end = p_start + piece_length_;
            const int64_t lo = std::max<int64_t>(p_start, abs);
            const int64_t hi = std::min<int64_t>(p_end, file_offset_ + file_size_);
            if (hi > lo) buffer += hi - lo;
        }
        const int64_t window_bytes = static_cast<int64_t>(want) * piece_length_;
        target_bytes = std::min(window_bytes, file_size_ - cur);
    }
    int64_t buf_pct = 0;
    if (target_bytes > 0 && buffer > 0) {
        buf_pct = std::min<int64_t>(100, (buffer * 100) / target_bytes);
    }

    std::string state = "idle";
    if (failed_.load()) {
        state = "error";
    } else if (cancelled_.load()) {
        state = "idle";
    } else if (!status_ok || !has_metadata) {
        state = "searching";
    } else if (file_size_ <= 0 || cur >= file_size_) {
        state = "idle";
    } else if (buf_pct >= 100) {
        state = "buffered";
    } else if (down_rate > 0) {
        state = "downloading";
    } else if (peers == 0 && buffer == 0) {
        state = "searching";
    } else {
        state = "buffering";
    }

    return "peers=" + std::to_string(peers)
        + " dl_kbps=" + std::to_string(down_rate / 1024)
        + " ul_kbps=" + std::to_string(up_rate / 1024)
        + " buf_pct=" + std::to_string(buf_pct)
        + " state=" + state;
}

Torrent::Torrent(const std::string& source, const std::string& cache, int file_index,
    uint64_t max_dl_kbps, uint64_t max_ul_kbps, const std::string& net_interface) {
    try {
        impl_ = std::make_unique<Impl>(source, cache, file_index,
            max_dl_kbps, max_ul_kbps, net_interface);
    } catch (std::runtime_error const&) {
        throw;
    } catch (std::exception const& e) {
        throw std::runtime_error(std::string("torrent initialization failed: ") + e.what());
    }
}

Torrent::~Torrent() = default;

int64_t Torrent::size() const { return impl_->size(); }
void Torrent::setRate(uint64_t rate) { impl_->playback_rate.store(rate); }
int64_t Torrent::read(char* dst, int64_t count) { return impl_->read(dst, count); }
int64_t Torrent::seek(int64_t offset) { return impl_->seek(offset); }
void Torrent::cancel() { impl_->cancel(); }
std::string Torrent::stats() const { return impl_->stats(); }
