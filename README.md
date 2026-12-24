# Bloodstream

Bloodstream is an account-free macOS media center written in [Blood](https://github.com/anomalyco/blood). It opens local files, HTTP(S) videos, magnet links and local `.torrent` files. Playback runs in its own mpv window.

## Use the app

Open `Bloodstream.app` in this directory. Choose **Open file** (⌘O) or **Open link** (⌘L) to play media directly. Press Escape to go back.

**Movies** and **Series** use Cinemeta for discovery by default. Cinemeta provides metadata and artwork. To get playable sources for catalog titles, open **Add-ons**, paste a trusted Stremio-compatible manifest URL and click **Install**. The app accepts HTTPS and loopback HTTP manifests. Installing a catalog provider can replace the default catalog for its supported types. Choose a title, then an episode if applicable, and select a source. Use media you have permission to access.

- Click a heart to save a title. **For you** sorts current results by genre overlap with favorites and completed titles on this Mac. **Calendar** shows dated episodes from up to 16 favorite series, starting 14 days ago.
- **Continue** resumes unfinished videos. **History** includes finished videos. The trash icon removes the entire local record, including its favorite flag. Saved links may expire; select a fresh source from the catalog if needed.
- In **Settings**, choose a light or dark theme, preferred resolution, or automatic next-episode playback. Autoplay starts off. When enabled, it picks the first ranked source after natural completion while the episode's stream list remains open.
- Choose **Find subtitles** on a stream list to query installed subtitle providers, or attach a subtitle file. For a local video with a separate subtitle, use **Open link → Add subtitle file → Open file**. In the player, use Space to pause, arrows to seek, `f` for fullscreen, `j` to cycle subtitles and `q` to close.

## Local data and network access

`~/Library/Application Support/Bloodstream/` holds the SQLite library, add-on configuration and settings. These files can contain full paths, manifest tokens and playback URLs in plaintext. Source URLs are also passed to helpers as process arguments. **Settings → History and resume** can pause history writes and resume lookups for this session. It does not erase prior activity.

Discovery, search, calendar and subtitle lookups send the relevant queries or title IDs to providers. Artwork loads from remote image hosts. Torrent playback can upload pieces and exposes your IP to peers. Trackerless magnets without a peer hint use the public DHT. No Bloodstream account, cloud library or analytics service is required.

`~/Library/Caches/Bloodstream/` contains posters and torrent data. The poster cache is capped at 32 MiB. The torrent scheduler limits requested pieces and the in-memory cache, but files on disk can grow to the full video size and persist across sessions. Stop playback and choose **Settings → Clear media cache** twice to delete cached media without touching the library.

## Build and test

Target: Apple Silicon, macOS 15 or later, Xcode Command Line Tools, Homebrew under `/opt/homebrew`, and Blood 0.0.19 at `~/.blood/bin/blood` (override `BLOOD` in make).

```sh
brew install pkgconf mpv libtorrent-rasterbar ffmpeg
make -j4
open Bloodstream.app
```

The build signs the bundle locally. It still loads Homebrew's mpv and libtorrent libraries at runtime. It is intended for this machine and has no Developer ID signature or notarization.

Run the following targets separately because Blood takes ownership of each package's build store:

```sh
make check
make test
make -j4 smoke
```

`test` runs the Blood suites plus a loopback torrent seeder and reader. `smoke` verifies signing, creates a silent clip with FFmpeg, plays it with a subtitle, then exercises the app's Continue, Favorites, torrent playback, completion and History paths under `build/smoke/`. It also renders an offscreen Metal preview. Neither test needs a public swarm. To capture a live catalog, run `Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/catalog.png"`. To inspect playback, run `BLOODSTREAM_DEBUG=1 Bloodstream.app/Contents/MacOS/bloodstream-player -- /absolute/path/to/video.mp4`; diagnostic output may include private URLs.

## Implementation

`app/` contains the Blood GPU interface, process supervision, cache management and SQLite library. `addons/` handles the Stremio protocol, `posters/` processes artwork, `player/` configures playback and reports progress, `scheduler/` calculates piece windows and deadlines, and `icon/` contains the icon generator. HTTP requests for metadata and posters use macOS `/usr/bin/curl` via direct arguments.

`native/torrent.cpp` adapts the C++ libtorrent API to a seekable verified-piece reader. `native/engine.mm` connects that reader to libmpv's callbacks and pumps the AppKit event loop required by its macOS video output. The Makefile builds the native bindings, links the Blood scheduler and packages the app.

This is an initial implementation of the Stremio protocol. It supports movie and series catalogs, metadata, direct URLs, torrent streams and HTTPS subtitle links. Provider-specific authentication, custom playback headers, DRM, cloud sync and automatic next-episode preloading are outside this version. HTTP seeking depends on server range support. The player has not been benchmarked for 4K, HDR or high-refresh-rate playback.
