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
    // Throws std::runtime_error on invalid input, unsafe torrent paths,
    // metadata timeout or session startup failure.
    Torrent(const std::string& source, const std::string& cache, int file_index);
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

    // One-line status: download speed, connected peers and buffered bytes.
    std::string stats() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
