// C ABI for the libmpv event union and the C++ libtorrent stream. Playback
// policy, arguments, buffer sizing and status reporting are owned by Blood.
#include "torrent.h"
#import <AppKit/AppKit.h>
#import <MediaPlayer/MediaPlayer.h>
#include <mpv/client.h>
#include <mpv/stream_cb.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {
mpv_handle *mpv;
std::unique_ptr<Torrent> stream;
std::string failure;
double position, duration;
bool windowed;

// Media keys and Now Playing are only wired in windowed mode. Command handlers
// can run on arbitrary threads, so every handler submits an async mpv command
// while holding command_mutex. bs_destroy() only takes that lock to detach the
// mpv handle; it never holds the lock while pumping AppKit events, so a media
// command dispatched on the main thread cannot deadlock shutdown.
std::mutex command_mutex;
std::atomic<bool> destroying{false};
std::string media_title;
bool paused;
bool now_playing_active;
std::chrono::steady_clock::time_point last_now_playing_update;
bool remote_registered;
NSMutableArray *remote_registrations;

// libmpv's macvk output dispatches work synchronously to the main thread.
// Keep AppKit serving events while mpv starts and tears down its surface.
void pump() {
    @autoreleasepool {
        NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
            untilDate:[NSDate dateWithTimeIntervalSinceNow:0.008]
            inMode:NSDefaultRunLoopMode dequeue:YES];
        if (event) [NSApp sendEvent:event];
    }
}
int withEvents(int (^operation)()) {
    if (!windowed) return operation();
    __block int rc = 0;
    dispatch_group_t group = dispatch_group_create();
    dispatch_group_async(group, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        rc = operation();
    });
    while (dispatch_group_wait(group, DISPATCH_TIME_NOW)) pump();
    return rc;
}

void sendMpvCommand(const std::vector<std::string> &parts) {
    std::lock_guard<std::mutex> lock(command_mutex);
    if (destroying.load() || !mpv) return;
    std::vector<const char *> args;
    args.reserve(parts.size() + 1);
    for (const auto &part : parts) args.push_back(part.c_str());
    args.push_back(nullptr);
    mpv_command_async(mpv, 0, args.data());
}

void updateNowPlaying(bool force) {
    if (!windowed || !now_playing_active) return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && now - last_now_playing_update < std::chrono::milliseconds(250)) return;
    last_now_playing_update = now;
    @autoreleasepool {
        NSMutableDictionary *info = [NSMutableDictionary dictionary];
        if (!media_title.empty()) {
            NSString *title = [[NSString alloc] initWithBytes:media_title.data()
                length:media_title.size() encoding:NSUTF8StringEncoding];
            if (title) info[MPMediaItemPropertyTitle] = title;
        }
        const double elapsed = (std::isfinite(position) && position > 0.0) ? position : 0.0;
        const double total = (std::isfinite(duration) && duration > 0.0) ? duration : 0.0;
        info[MPMediaItemPropertyPlaybackDuration] = @(total);
        info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = @(elapsed);
        info[MPNowPlayingInfoPropertyPlaybackRate] = @(paused ? 0.0 : 1.0);
        info[MPNowPlayingInfoPropertyDefaultPlaybackRate] = @(1.0);
        [MPNowPlayingInfoCenter defaultCenter].nowPlayingInfo = info;
    }
}

void registerRemoteCommand(MPRemoteCommand *command,
    MPRemoteCommandHandlerStatus (^handler)(MPRemoteCommandEvent *)) {
    if (!command) return;
    id target = [command addTargetWithHandler:handler];
    if (!target) return;
    if ([command respondsToSelector:@selector(setEnabled:)]) command.enabled = YES;
    if (!remote_registrations) remote_registrations = [NSMutableArray array];
    [remote_registrations addObject:@[command, target]];
}

void setupRemoteCommands() {
    if (!windowed || remote_registered) return;
    @autoreleasepool {
        MPRemoteCommandCenter *center = [MPRemoteCommandCenter sharedCommandCenter];
        if (!center) return;
        remote_registered = true;
        if ([center respondsToSelector:@selector(togglePlayPauseCommand)]) {
            registerRemoteCommand(center.togglePlayPauseCommand,
                ^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *event) {
                    (void)event;
                    sendMpvCommand({"cycle", "pause"});
                    return MPRemoteCommandHandlerStatusSuccess;
                });
        }
        if ([center respondsToSelector:@selector(playCommand)]) {
            registerRemoteCommand(center.playCommand,
                ^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *event) {
                    (void)event;
                    sendMpvCommand({"set", "pause", "no"});
                    return MPRemoteCommandHandlerStatusSuccess;
                });
        }
        if ([center respondsToSelector:@selector(pauseCommand)]) {
            registerRemoteCommand(center.pauseCommand,
                ^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *event) {
                    (void)event;
                    sendMpvCommand({"set", "pause", "yes"});
                    return MPRemoteCommandHandlerStatusSuccess;
                });
        }
        if ([center respondsToSelector:@selector(changePlaybackPositionCommand)]) {
            registerRemoteCommand(center.changePlaybackPositionCommand,
                ^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *event) {
                    if (![event isKindOfClass:[MPChangePlaybackPositionCommandEvent class]])
                        return MPRemoteCommandHandlerStatusCommandFailed;
                    double target = ((MPChangePlaybackPositionCommandEvent *)event).positionTime;
                    if (!std::isfinite(target) || target < 0.0) target = 0.0;
                    char offset[64];
                    std::snprintf(offset, sizeof(offset), "%.3f", target);
                    sendMpvCommand({"seek", offset, "absolute"});
                    return MPRemoteCommandHandlerStatusSuccess;
                });
        }
    }
}

void teardownRemoteCommands() {
    if (!windowed) return;
    @autoreleasepool {
        if (remote_registrations) {
            for (NSArray *pair in remote_registrations) {
                if (pair.count >= 2) {
                    MPRemoteCommand *command = (MPRemoteCommand *)pair[0];
                    id target = pair[1];
                    [command removeTarget:target];
                }
            }
            [remote_registrations removeAllObjects];
        }
        remote_registrations = nil;
        [MPNowPlayingInfoCenter defaultCenter].nowPlayingInfo = nil;
        remote_registered = false;
        now_playing_active = false;
    }
}

int open_stream(void *opaque, char *, mpv_stream_cb_info *cb) {
    cb->cookie = opaque;
    cb->read_fn = [](void *t, char *data, uint64_t count) -> int64_t {
        try { return static_cast<Torrent *>(t)->read(data, count); }
        catch (...) { return -1; }
    };
    cb->seek_fn = [](void *t, int64_t offset) -> int64_t {
        try { return static_cast<Torrent *>(t)->seek(offset); }
        catch (...) { return -1; }
    };
    cb->size_fn = [](void *t) { return static_cast<Torrent *>(t)->size(); };
    cb->cancel_fn = [](void *t) { static_cast<Torrent *>(t)->cancel(); };
    cb->close_fn = [](void *) {};
    return 0;
}

int result(int code) {
    if (code < 0) failure = mpv_error_string(code);
    return code;
}
}

extern "C" {
int bs_init(uint32_t headless) {
    windowed = !headless;
    if (windowed) {
        @autoreleasepool {
            [NSApplication sharedApplication];
            [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
            [NSApp finishLaunching];
            [NSApp activate];
        }
    }
    destroying.store(false);
    mpv = mpv_create();
    if (mpv && std::getenv("BLOODSTREAM_DEBUG")) mpv_request_log_messages(mpv,"warn");
    if (windowed && mpv) setupRemoteCommands();
    return result(mpv ? 0 : MPV_ERROR_NOMEM);
}
int bs_option(const char *k, size_t kn, const char *v, size_t vn) {
    return result(mpv_set_option_string(mpv, std::string(k,kn).c_str(), std::string(v,vn).c_str()));
}
// The string option parser would split URLs on ':'; pass one literal path.
int bs_file_option(const char *k, size_t kn, const char *v, size_t vn) {
    std::string path(v,vn);
    mpv_node file{};
    file.format = MPV_FORMAT_STRING;
    file.u.string = path.data();
    mpv_node_list list{1, &file, nullptr};
    mpv_node array{};
    array.format = MPV_FORMAT_NODE_ARRAY;
    array.u.list = &list;
    return result(mpv_set_option(mpv, std::string(k,kn).c_str(), MPV_FORMAT_NODE, &array));
}
// List options are passed as a NUL-separated UTF-8 blob so values containing
// commas or colons (for example "Name: Value" headers) never pass through
// mpv_set_option_string's comma parser. Each entry becomes an MPV_FORMAT_STRING
// element of an MPV_FORMAT_NODE_ARRAY.
int bs_list_option(const char *k, size_t kn, const char *v, size_t vn) {
    std::vector<std::string> items;
    size_t start = 0;
    for (size_t i = 0; i <= vn; ++i) {
        if (i == vn || v[i] == '\0') {
            if (i > start) items.emplace_back(v + start, i - start);
            start = i + 1;
        }
    }
    if (items.empty()) return 0;
    std::vector<mpv_node> nodes(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        nodes[i].format = MPV_FORMAT_STRING;
        nodes[i].u.string = items[i].data();
    }
    mpv_node_list list{};
    list.num = static_cast<int64_t>(nodes.size());
    list.values = nodes.data();
    list.keys = nullptr;
    mpv_node array{};
    array.format = MPV_FORMAT_NODE_ARRAY;
    array.u.list = &list;
    return result(mpv_set_option(mpv, std::string(k,kn).c_str(), MPV_FORMAT_NODE, &array));
}
int bs_load(const char *src, size_t n, const char *cache, size_t cn, int index, uint32_t torrent,
            uint64_t max_dl_kbps, uint64_t max_ul_kbps, const char *iface, size_t iface_n) {
    try {
        std::string path(src,n);
        int rc;
        if (windowed) {
            media_title.clear();
            paused = false;
            now_playing_active = false;
        }
        if (torrent) {
            stream = std::make_unique<Torrent>(path, std::string(cache,cn), index,
                max_dl_kbps, max_ul_kbps, std::string(iface, iface_n));
            path = "bstorrent://media";
        }
        rc = withEvents(^int {
            int code = mpv_initialize(mpv);
            if (code < 0) return code;
            if (stream) {
                code = mpv_stream_cb_add_ro(mpv,"bstorrent",stream.get(),open_stream);
                if (code < 0) return code;
            }
            mpv_observe_property(mpv, 1, "time-pos", MPV_FORMAT_DOUBLE);
            mpv_observe_property(mpv, 2, "duration", MPV_FORMAT_DOUBLE);
            mpv_observe_property(mpv, 3, "media-title", MPV_FORMAT_STRING);
            mpv_observe_property(mpv, 4, "pause", MPV_FORMAT_FLAG);
            const char *load[] = {"loadfile",path.c_str(),nullptr};
            return mpv_command(mpv,load);
        });
        return result(rc);
    } catch (const std::exception &e) {
        failure = e.what();
        return -1;
    }
}
int bs_step() {
    if (windowed) pump();
    auto *event = mpv_wait_event(mpv,windowed ? 0 : 0.2);
    if (event->event_id == MPV_EVENT_LOG_MESSAGE) {
        const auto *log = static_cast<mpv_event_log_message *>(event->data);
        std::fprintf(stderr,"%s: %s",log->prefix,log->text);
    }
    if (event->event_id == MPV_EVENT_SHUTDOWN) return 2;
    if (event->event_id == MPV_EVENT_END_FILE) {
        const auto *end = static_cast<mpv_event_end_file *>(event->data);
        if (end->reason == MPV_END_FILE_REASON_ERROR) return result(end->error);
        if (end->reason == MPV_END_FILE_REASON_REDIRECT) return 0;
        return end->reason == MPV_END_FILE_REASON_EOF ? 1 : 2;
    }
    if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
        const auto *property = static_cast<mpv_event_property *>(event->data);
        bool dirty = false;
        bool force = false;
        if (event->reply_userdata == 1 && property->format == MPV_FORMAT_DOUBLE && property->data) {
            position = *static_cast<double *>(property->data);
            dirty = true;
        } else if (event->reply_userdata == 2 && property->format == MPV_FORMAT_DOUBLE && property->data) {
            duration = *static_cast<double *>(property->data);
            dirty = true;
            force = true;
            if (stream && duration >= 1)
                stream->setRate(static_cast<uint64_t>(stream->size() / duration));
        } else if (event->reply_userdata == 3 && property->format == MPV_FORMAT_STRING && property->data) {
            const char *value = *static_cast<char **>(property->data);
            media_title = value ? value : "";
            now_playing_active = true;
            dirty = true;
            force = true;
        } else if (event->reply_userdata == 4 && property->format == MPV_FORMAT_FLAG && property->data) {
            paused = *static_cast<int *>(property->data) != 0;
            now_playing_active = true;
            dirty = true;
            force = true;
        }
        if (windowed && dirty) updateNowPlaying(force);
    }
    return 0;
}
double bs_position() { return position; }
double bs_duration() { return duration; }
uint64_t bs_message(void *out, size_t len) {
    auto msg = failure.empty() && stream ? stream->stats() : failure;
    size_t count = std::min(msg.size(), len);
    std::memcpy(out,msg.data(),count);
    return count;
}
void bs_destroy() {
    teardownRemoteCommands();
    destroying.store(true);
    if (stream) stream->cancel();
    mpv_handle *local_mpv = nullptr;
    {
        std::lock_guard<std::mutex> lock(command_mutex);
        local_mpv = mpv;
        mpv = nullptr;
    }
    // Do not hold command_mutex across withEvents(): pumping AppKit here can
    // dispatch a media-key handler that needs the same mutex.
    if (local_mpv) withEvents(^int { mpv_terminate_destroy(local_mpv); return 0; });
    stream.reset();
}
}
