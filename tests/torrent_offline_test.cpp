// Deterministic offline test for native/torrent.cpp.
// Uses only loopback peers (magnet x.pe hint), no trackers, no DHT, no public
// swarms. Run with `make test` or create the player fixture with `make smoke`.

#include "native/torrent.h"

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/alert_types.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_status.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

int g_failures = 0;

void check(bool cond, std::string const& what) {
    if (!cond) {
        std::cerr << "FAIL: " << what << "\n";
        ++g_failures;
    }
}

std::map<std::string, std::string> parseStats(std::string const& line) {
    std::map<std::string, std::string> fields;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && line[i] == ' ') ++i;
        size_t j = i;
        while (j < line.size() && line[j] != ' ') ++j;
        if (j > i) {
            std::string token = line.substr(i, j - i);
            auto eq = token.find('=');
            if (eq != std::string::npos) fields[token.substr(0, eq)] = token.substr(eq + 1);
        }
        i = j;
    }
    return fields;
}

bool parseU64(std::string const& text, uint64_t& out) {
    if (text.empty()) return false;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
    }
    out = value;
    return true;
}

void checkStatsShape(Torrent const& t, std::string const& context) {
    const std::string line = t.stats();
    auto fields = parseStats(line);
    check(fields.size() == 5, context + ": stats has five key=value fields: " + line);
    for (char const* key : {"peers", "dl_kbps", "ul_kbps", "buf_pct"}) {
        uint64_t value = 0;
        check(fields.count(key) == 1 && parseU64(fields[key], value),
            context + ": numeric field " + key + " in: " + line);
        if (std::string(key) == "buf_pct") {
            check(value <= 100, context + ": buf_pct within 0..100: " + line);
        }
    }
    check(fields.count("state") == 1, context + ": state field in: " + line);
    const std::string state = fields["state"];
    check(state == "searching" || state == "buffering" || state == "downloading"
        || state == "buffered" || state == "idle" || state == "error",
        context + ": known state in: " + line);
}

std::vector<char> makeData(size_t n, uint32_t seed) {
    std::vector<char> out(n);
    uint32_t x = seed;
    for (size_t i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        out[i] = static_cast<char>(x >> 24);
    }
    return out;
}

void writeFile(fs::path const& p, std::vector<char> const& data) {
    std::ofstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("cannot write " + p.string());
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!f) throw std::runtime_error("write failed " + p.string());
}

std::string hexHash(lt::sha1_hash const& h) {
    static char const* d = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 20; ++i) {
        unsigned char c = static_cast<unsigned char>(h.data()[i]);
        out.push_back(d[c >> 4]);
        out.push_back(d[c & 15]);
    }
    return out;
}

lt::settings_pack offlineSettings(std::string const& listen) {
    lt::settings_pack sp;
    sp.set_bool(lt::settings_pack::enable_dht, false);
    sp.set_bool(lt::settings_pack::enable_lsd, false);
    sp.set_bool(lt::settings_pack::enable_upnp, false);
    sp.set_bool(lt::settings_pack::enable_natpmp, false);
    sp.set_bool(lt::settings_pack::allow_multiple_connections_per_ip, true);
    sp.set_str(lt::settings_pack::listen_interfaces, listen);
    sp.set_int(lt::settings_pack::alert_mask,
        static_cast<int>(static_cast<std::uint32_t>(
            lt::alert_category::error | lt::alert_category::status)));
    return sp;
}

} // namespace

int main(int argc, char **argv) {
    // Create a trackerless local fixture in an isolated test home. The
    // packaged player will have to verify and seek the actual video data.
    if (argc == 3) {
        const fs::path movie = fs::absolute(argv[1]);
        std::vector<lt::create_file_entry> layout;
        layout.emplace_back(movie.filename().string(), fs::file_size(movie));
        lt::create_torrent torrent(std::move(layout), 16384, lt::create_torrent::v1_only);
        lt::set_piece_hashes(torrent, movie.parent_path().string());
        auto bytes = torrent.generate_buf();
        const auto path = movie.parent_path() / "fixture.torrent";
        std::ofstream(path, std::ios::binary).write(bytes.data(), bytes.size());
        auto meta = lt::load_torrent_file(path.string());
        auto dest = fs::path(argv[2]) / hexHash(meta.ti->info_hashes().v1);
        fs::create_directories(dest);
        fs::copy_file(movie, dest / movie.filename(), fs::copy_options::overwrite_existing);
        return 0;
    }
    fs::path root;
    {
        std::string tmpl = (fs::temp_directory_path() / "bs-torrent-test-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        if (!made) {
            std::cerr << "mkdtemp failed\n";
            return 2;
        }
        root = made;
    }

    fs::path seed_dir = root / "seed";
    fs::path cache_dir = root / "cache";
    fs::create_directories(seed_dir / "testroot");
    fs::create_directories(cache_dir);

    constexpr size_t kVideoSize = 9 * 1024 * 1024 + 12345;
    constexpr int kPieceSize = 256 * 1024;
    std::vector<char> video = makeData(kVideoSize, 0xC0FFEEu);
    std::vector<char> readme = makeData(137, 0x1234u);
    writeFile(seed_dir / "testroot" / "movie.mkv", video);
    writeFile(seed_dir / "testroot" / "readme.txt", readme);

    fs::path torrent_path = root / "test.torrent";
    std::string metainfo;
    {
        std::vector<lt::create_file_entry> files;
        files.emplace_back("testroot/movie.mkv", video.size());
        files.emplace_back("testroot/readme.txt", readme.size());
        lt::create_torrent ct(std::move(files), kPieceSize, lt::create_torrent::v1_only);
        lt::set_piece_hashes(ct, seed_dir.string());
        std::vector<char> torrent_bytes = ct.generate_buf();
        metainfo.assign(torrent_bytes.begin(), torrent_bytes.end());
        std::ofstream f(torrent_path, std::ios::binary);
        f.write(torrent_bytes.data(), static_cast<std::streamsize>(torrent_bytes.size()));
    }

    // Start an offline seeder bound to loopback.
    lt::session seeder(lt::session_params(offlineSettings("127.0.0.1:0")));
    {
        lt::error_code ec;
        lt::add_torrent_params satp = lt::load_torrent_file(torrent_path.string(), ec,
            lt::load_torrent_limits());
        if (ec) {
            std::cerr << "FAIL: load seed torrent: " << ec.message() << "\n";
            return 2;
        }
        satp.save_path = seed_dir.string();
        lt::torrent_handle sh = seeder.add_torrent(std::move(satp));
        auto deadline = std::chrono::steady_clock::now() + 15s;
        while (!sh.status().is_seeding && std::chrono::steady_clock::now() < deadline) {
            seeder.wait_for_alert(100ms);
            std::vector<lt::alert*> alerts;
            seeder.pop_alerts(&alerts);
        }
        if (!sh.status().is_seeding) {
            std::cerr << "FAIL: seeder did not become ready\n";
            return 2;
        }
    }
    unsigned short seeder_port = seeder.listen_port();
    if (seeder_port == 0) {
        std::cerr << "FAIL: seeder has no listen port\n";
        return 2;
    }

    std::string torrent_info_hash;
    {
        lt::error_code ec;
        lt::add_torrent_params atp = lt::load_torrent_file(torrent_path.string(), ec,
            lt::load_torrent_limits());
        torrent_info_hash = hexHash(atp.ti->info_hashes().v1);
    }

    // 1) Magnet streaming via local peer hint, auto-select largest video.
    std::string magnet = "magnet:?xt=urn:btih:" + torrent_info_hash
        + "&dn=testroot&x.pe=127.0.0.1:" + std::to_string(seeder_port);

    try {
        Torrent t(magnet, cache_dir.string(), -1);
        check(t.size() == static_cast<int64_t>(video.size()), "magnet: auto-selected video size");

        std::vector<char> got(video.size());
        int64_t off = 0;
        while (off < static_cast<int64_t>(got.size())) {
            int64_t n = t.read(got.data() + off, 64 * 1024);
            if (n <= 0) break;
            off += n;
        }
        check(off == static_cast<int64_t>(video.size()), "magnet: streamed full selected file");
        check(got == video, "magnet: streamed bytes match original");

        check(t.seek(1'234'567) == 1'234'567, "magnet: seek returns new offset");
        std::vector<char> slice(40'000);
        int64_t n = t.read(slice.data(), static_cast<int64_t>(slice.size()));
        check(n == static_cast<int64_t>(slice.size()), "magnet: read after seek");
        check(std::memcmp(slice.data(), video.data() + 1'234'567, slice.size()) == 0,
            "magnet: seeked bytes match original");

        check(t.seek(static_cast<int64_t>(video.size())) == static_cast<int64_t>(video.size()),
            "magnet: seek to EOF");
        char eof_byte = 0;
        check(t.read(&eof_byte, 1) == 0, "magnet: read at EOF returns 0");

        checkStatsShape(t, "magnet");
        auto magnet_stats = parseStats(t.stats());
        check(magnet_stats["state"] == "idle" && magnet_stats["buf_pct"] == "0",
            "magnet: stats at EOF report idle/buf_pct=0: " + t.stats());
        std::cout << "stats: " << t.stats() << "\n";
    } catch (std::exception const& e) {
        check(false, std::string("magnet streaming threw: ") + e.what());
    }

    // 1b) Seek near the end, consume to EOF, then seek back to an
    // undownloaded earlier part (tests reprioritization after finished window).
    {
        fs::path seek_cache = root / "seek-cache";
        fs::create_directories(seek_cache);
        try {
            Torrent t(magnet, seek_cache.string(), -1);
            const int64_t near_end = t.size() - 400'000;
            check(t.seek(near_end) == near_end, "seek: seek near end");
            std::vector<char> tail(500'000);
            int64_t n = t.read(tail.data(), static_cast<int64_t>(tail.size()));
            check(n == 400'000, "seek: read to EOF from near end");
            check(std::memcmp(tail.data(), video.data() + near_end, 400'000) == 0,
                "seek: tail bytes match");
            check(t.seek(0) == 0, "seek: seek back to start");
            std::vector<char> head(100'000);
            n = t.read(head.data(), static_cast<int64_t>(head.size()));
            check(n == static_cast<int64_t>(head.size()), "seek: read start after seeking back");
            check(std::memcmp(head.data(), video.data(), head.size()) == 0,
                "seek: bytes after seeking back match");
        } catch (std::exception const& e) {
            check(false, std::string("seek test threw: ") + e.what());
        }
    }

    // 2) .torrent source with preseeded isolated cache (no peers needed).
    fs::path preseed_cache = root / "preseed-cache";
    fs::path preseed_iso = preseed_cache / torrent_info_hash;
    fs::create_directories(preseed_iso);
    fs::create_directories(preseed_iso / "testroot");
    writeFile(preseed_iso / "testroot" / "movie.mkv", video);
    writeFile(preseed_iso / "testroot" / "readme.txt", readme);
    try {
        Torrent t(metainfo, preseed_cache.string(), -1);
        check(t.size() == static_cast<int64_t>(video.size()), "preseed: video size");
        std::vector<char> got(video.size());
        int64_t off = 0;
        while (off < static_cast<int64_t>(got.size())) {
            int64_t n = t.read(got.data() + off, 101 * 1024);
            if (n <= 0) break;
            off += n;
        }
        check(off == static_cast<int64_t>(video.size()) && got == video,
            "preseed: read all bytes from preseeded cache");
        checkStatsShape(t, "preseed");
        auto preseed_stats = parseStats(t.stats());
        check(preseed_stats["state"] == "idle" && preseed_stats["buf_pct"] == "0"
            && preseed_stats["peers"] == "0" && preseed_stats["dl_kbps"] == "0"
            && preseed_stats["ul_kbps"] == "0",
            "preseed: offline stats at EOF are deterministic: " + t.stats());
    } catch (std::exception const& e) {
        check(false, std::string("preseed .torrent threw: ") + e.what());
    }

    // 3) Explicit file_index for a non-video file from preseeded cache.
    try {
        Torrent t(metainfo, preseed_cache.string(), 1);
        check(t.size() == static_cast<int64_t>(readme.size()), "file_index: size");
        std::vector<char> got(readme.size());
        int64_t n = t.read(got.data(), static_cast<int64_t>(got.size()));
        check(n == static_cast<int64_t>(readme.size()) && got == readme,
            "file_index: read explicit file");
    } catch (std::exception const& e) {
        check(false, std::string("file_index read threw: ") + e.what());
    }

    // 4) Unsafe symlink in cache path must be rejected.
    {
        fs::path link_cache = root / "link-cache";
        fs::create_directories(link_cache);
        std::error_code ec;
        fs::create_directory_symlink(seed_dir, link_cache / torrent_info_hash, ec);
        bool threw = false;
        try {
            Torrent t(metainfo, link_cache.string(), -1);
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "symlink cache path is rejected");
    }

    // 5) Invalid file_index is rejected.
    {
        bool threw = false;
        try {
            Torrent t(metainfo, preseed_cache.string(), 99);
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "out-of-range file_index is rejected");
    }

    // 6) cancel() unblocks a read with no peers.
    {
        fs::path empty_cache = root / "empty-cache";
        fs::create_directories(empty_cache);
        try {
            Torrent t(metainfo, empty_cache.string(), -1);
            std::atomic<int64_t> result{-999};
            std::thread reader([&] {
                char buf[4096];
                result.store(t.read(buf, sizeof(buf)));
            });
            std::this_thread::sleep_for(250ms);
            auto start = std::chrono::steady_clock::now();
            t.cancel();
            reader.join();
            auto elapsed = std::chrono::steady_clock::now() - start;
            check(result.load() == -1, "cancel: blocked read returns -1");
            check(elapsed < 2s, "cancel: blocked read unblocks promptly");
            checkStatsShape(t, "cancel");
            auto cancel_stats = parseStats(t.stats());
            check(cancel_stats["state"] == "idle", "cancel: stats report idle: " + t.stats());
        } catch (std::exception const& e) {
            check(false, std::string("cancel test threw: ") + e.what());
        }
    }

    // 7) Non-zero bandwidth limits initialize cleanly offline.
    {
        try {
            Torrent t(metainfo, preseed_cache.string(), -1, 5120, 250, "");
            check(t.size() == static_cast<int64_t>(video.size()), "limits: video size with rate limits");
            checkStatsShape(t, "limits");
        } catch (std::exception const& e) {
            check(false, std::string("limits test threw: ") + e.what());
        }
    }

    // 8) A syntactically valid interface is accepted for preseeded playback.
    {
        try {
            Torrent t(metainfo, preseed_cache.string(), -1, 10240, 1024, "127.0.0.1");
            check(t.size() == static_cast<int64_t>(video.size()), "interface: video size with loopback binding");
            char first = 0;
            check(t.read(&first, 1) == 1 && first == video[0], "interface: read with loopback binding");
        } catch (std::exception const& e) {
            check(false, std::string("valid interface test threw: ") + e.what());
        }
    }

    // 9) Malformed interface strings are rejected before touching the cache or session.
    {
        fs::path bad_cache = root / "bad-interface-cache";
        bool threw = false;
        std::string message;
        try {
            Torrent t(metainfo, bad_cache.string(), -1, 0, 0, "en0 bad;rm");
        } catch (std::runtime_error const& e) {
            threw = true;
            message = e.what();
        }
        check(threw && message.find("interface") != std::string::npos,
            "malformed interface is rejected clearly: " + message);
        check(!fs::exists(bad_cache), "malformed interface rejected before cache creation");
    }

    std::error_code ec;
    fs::remove_all(root, ec);

    if (g_failures == 0) {
        std::cout << "PASS: all offline torrent tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " test(s) failed\n";
    return 1;
}
