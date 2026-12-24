#pragma once

#include <cstdint>
#include <memory>
#include <string>

// Blocking, seekable reader for one file inside a torrent (magnet URI or
// .torrent file). Downloads pieces on demand around the playback position; it
// never downloads the whole torrent eagerly.
class Torrent {
public:
    // source: magnet URI or raw bencoded .torrent bytes.
    // cache:  directory used for this torrent's isolated piece cache.
    // file_index: desired file index, or -1 to auto-select the largest video
    //             file (falling back to the largest file).
    // max_dl_kbps / max_ul_kbps: session bandwidth limits in KiB/s; 0 means
    //             unlimited.
    // net_interface: optional interface name or IP address (for example
    //             "en0" or "utun4") to bind outgoing and listening sockets to.
    //             Empty means automatic/default. Throws std::runtime_error on
    //             invalid input, unsafe torrent paths, metadata timeout or
    //             session startup failure.
    Torrent(const std::string& source, const std::string& cache, int file_index,
            uint64_t max_dl_kbps = 0, uint64_t max_ul_kbps = 0,
            const std::string& net_interface = std::string());
    ~Torrent();

    Torrent(const Torrent&) = delete;
    Torrent& operator=(const Torrent&) = delete;

    // Size in bytes of the selected file.
    int64_t size() const;
    void setRate(uint64_t bytes_per_second);

    // Reads up to count bytes at the current position. Returns the number of
    // bytes read, 0 at EOF, or -1 on error/cancellation. Blocks until the
    // required verified pieces are available.
    int64_t read(char* dst, int64_t count);

    // Moves the stream position (clamped to [0, size]) and re-prioritizes
    // downloading around the new position. Returns the new offset or -1.
    int64_t seek(int64_t offset);

    // Thread-safe; causes a blocked read() to return -1 promptly.
    void cancel();

    // Structured one-line status:
    //   peers=<n> dl_kbps=<n> ul_kbps=<n> buf_pct=<n> state=<searching|buffering|downloading|buffered|idle|error>
    std::string stats() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
