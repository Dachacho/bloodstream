# Bloodstream

Bloodstream is an account-free macOS media center written in [Blood](https://github.com/anomalyco/blood). It opens local files, HTTP(S) videos, magnet links and local `.torrent` files. Playback runs in its own mpv window.

## Use the app

Open `Bloodstream.app` in this directory. The default view is a cinematic catalog: a widescreen spotlight (arrow controls or the progress ticks to browse it), followed by a poster wall. On smaller windows the wall reflows. In the catalog and library, use the search field, the heart button, and the **For you** sort. **Movies** and **Series** use Cinemeta for discovery by default; it supplies metadata and artwork, not playable streams.

- **Open file** (⌘O) or **Open link** (⌘L) plays your own media immediately. Escape goes back. To play a local video with a separate subtitle, use **Open link → Add subtitle file → Open file**.
- To get playable sources for catalog titles, open **Add-ons**, paste a trusted Stremio-compatible manifest URL and click **Install**. HTTPS and loopback HTTP manifests are accepted. Installing a streaming provider can replace the default catalog for its supported types. Choose a catalog title, then an episode if applicable, and select a source. Use media you have permission to access. Two official Stremio add-ons verified with this build:
  - **Public Domain Movies** — `https://caching.stremio.net/publicdomainmovies.now.sh/manifest.json` (public-domain film catalog and torrent streams; peer availability varies).
  - **OpenSubtitles v3** — `https://opensubtitles-v3.strem.io/manifest.json` (subtitle lookup for movie and series streams).

  These are third-party services and may change or disappear.
- Click a heart to save a title. **For you** sorts current results by genre overlap with favorite or completed titles on this Mac. **Calendar** shows dated episodes from up to 16 favorite series, starting 14 days ago.
- **Continue** resumes unfinished videos; **History** lists finished and unfinished entries. The trash action removes the whole local record, including its favorite flag. Saved links may expire; choose a fresh source from the catalog if so.
- **Settings** switches between charcoal dark and warm light themes, changes preferred source resolution, toggles next-episode autoplay, pauses history/resume for the session, and clears cached media. **Reduce motion** calms the app's transitions, hover movement, and canvas animation. It follows your choice in Settings, not the system accessibility preference.
- In the player: Space pauses, arrow keys seek, `f` toggles fullscreen, `j` cycles subtitles, and `q` closes.

The visual system uses warm ink and vermilion accents, a hand-drawn canvas brand mark and film-gate loader, a custom equalizer/progress transport, editorial condensed titles, and timed spotlight and gallery transitions. Motion is driven by Blood `pkg/ui` springs and timestamps; nothing loops when playback and loading are idle.

## Local data, caches, and network access

`~/Library/Application Support/Bloodstream/` holds the SQLite library (`library.sqlite`), installed add-on manifests and tokens (`addons.json`), and preferences (`settings.json`). These files can contain titles, full local paths, remote source URLs, and manifest tokens in plaintext. Source URLs are also passed to helpers as process arguments. **Settings → History and resume** pauses new history writes and resume lookups for the current session; it does not erase earlier activity.

`~/Library/Caches/Bloodstream/Posters/` holds 320×480 poster textures, `Backdrops/` holds 1344×480 spotlight stills with a left-side scrim, and `Torrents/` holds libtorrent's piece data. Each artwork directory is pruned to about 32 MiB at 6 px per point. Torrent data is persistent per info hash and can grow to the full video size; the in-memory reader window is bounded, but the on-disk cache is not automatically capped. **Settings → Clear media cache** requires a second confirmation while playback is stopped, then deletes only these three cache folders; the library and settings remain.

Discovery, search, calendar and subtitle lookups send the relevant queries or title IDs to configured providers. Posters and stills load from remote image hosts. Torrent playback can expose your IP address and upload pieces to peers. Trackerless magnets without peer hints use the public DHT; when a streaming add-on supplies a bare info hash or magnet with no trackers, Bloodstream adds four public BitTorrent trackers to help find peers. Other torrents use their supplied trackers or peer hints. No Bloodstream account, cloud library, analytics, or telemetry service is involved.

## Build and test

Requirements: Apple Silicon, macOS 15 or later, Xcode Command Line Tools, Homebrew under `/opt/homebrew`, and Blood 0.0.19 at `~/.blood/bin/blood` (override `BLOOD=...` for make).

```sh
brew install pkgconf mpv libtorrent-rasterbar ffmpeg
make -j4
open Bloodstream.app
```

The build creates the bundle in `Bloodstream.app`, fills it with four Blood executables and the icon, and signs it ad hoc. It loads Homebrew's mpv and libtorrent dylibs at runtime. There is no Developer ID, notarization, sandbox, or App Store packaging.

Run these targets separately; Blood owns each package's build store and does not tolerate concurrent builds in one package:

```sh
make check   # blood check and lint for app, addons, posters, player, scheduler, icon
make test    # Blood test suites plus the offline libtorrent test
make -j4 smoke
```

`make test` exercises SQLite library behavior, cache deletion and symlink safety, add-on protocol normalization and HTTP, subtitle lookup, poster/backdrop processing, player arguments, the buffering scheduler, icon generation, gallery behavior, and a loopback-only libtorrent seeder/reader with seeking and cancellation. `make smoke` verifies the signature, creates a silent clip with FFmpeg, plays it headlessly with a subtitle, runs the app's Continue/Favorites/torrent/History flow against `build/smoke/`, and renders the deterministic UI preview sheets (`build/preview.png`, `build/detail.png`, etc.). It joins no public swarm.

Useful development commands:

```sh
# Render deterministic UI sheets without network or touching real app data.
Bloodstream.app/Contents/MacOS/Bloodstream --preview

# Capture the live movie catalog from Cinemeta (or another route).
Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/catalog.png"
Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/settings.png" settings

# Select the first catalog item during capture to inspect a detail route.
Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/items.png" movie 0

# Read libmpv diagnostics on stderr while debugging playback.
BLOODSTREAM_DEBUG=1 Bloodstream.app/Contents/MacOS/bloodstream-player -- /absolute/path/video.mp4
```

`--capture` uses an isolated `HOME` when you set it, for example `HOME="$PWD/build/demo"`. Debug logs and captures can contain private URLs.

## Implementation and boundaries

- `app/` — Blood UI shell (`view.blood`, `spotlight.blood`, `panels.blood`, `gallery.blood`, `signal.blood`), state and event loop (`main.blood`, `controller.blood`, `model.blood`), playback progress (`play.blood`), spotlight image staging (`stage.blood`), local SQLite library, cache cleanup, process supervision and preview/smoke harnesses.
- `addons/` — Blood Stremio-compatible add-on manifest installation, catalogs, details, episode normalization, release calendar, streams and subtitles. Network requests use macOS `/usr/bin/curl` with fixed argv, no shell.
- `posters/` — Blood poster and backdrop downloader, BLAKE3-keyed cache, image decoding with `pkg/image`, resizing, scrim application and pruning.
- `player/` — Blood player CLI, argument validation, mpv option setup and progress/status reporting. `scheduler/` — Blood piece-window and deadline policy shared with libtorrent.
- `icon/` — native icon art, test and `.icns` assembler written in Blood.
- `native/torrent.cpp` — the only substantial non-Blood code: libtorrent's C++ API is the upstream torrent engine. It validates filesystem paths, adapts verified pieces to a seekable stream and calls the Blood scheduler exports.
- `native/engine.mm` — the narrow Objective-C++/AppKit adapter for libmpv's stream callback and macOS video-output run loop. UI layout and playback policy stay in Blood.

Stremio support is partial: it implements movie and series catalogs, metadata, direct streams, magnet/info-hash streams and subtitle lists. Provider-specific authentication headers, custom request options, DRM, and cloud sync are not supported. The player has not been benchmarked for 4K/HDR/high-refresh performance. HTTP seeking depends on server range support. Add-on manifests and media metadata are untrusted network input and are handled best-effort; this is a local-first application, not a sandboxed security boundary.
