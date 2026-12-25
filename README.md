# Bloodstream

Bloodstream is an account-free macOS **streaming client** written in [Blood](https://github.com/anomalyco/blood). It browses Stremio-compatible add-ons, ranks their sources and plays them in a separate mpv window. It hosts no media and bundles no content add-ons.

![Bloodstream Home](docs/screenshots/home.png)

| Stream Picker & Ranking | Add-on Manager | Settings (Warm Light Theme) |
| :---: | :---: | :---: |
| ![Stream Picker](docs/screenshots/streams.png) | ![Add-on Manager](docs/screenshots/addons.png) | ![Settings](docs/screenshots/settings.png) |

## Use the app

Open `Bloodstream.app`. The default room is **Home**, a streaming dashboard with Continue Watching plus shelves built from Cinemeta and installed catalog add-ons. Primary rooms are **Home, Movies, Series, Library, Add-ons, Settings**.

- **Home:** page through shelves with the chevrons or open **See all**. The top search bar searches movies and series across Cinemeta and every enabled add-on catalog that declares a search extra, deduplicating by `(type, id)` and grouping Movies before Series; filter with **All / Movies / Series** pills. Clicking a result opens its detail page. Continue Watching comes from the local library.
- **Add-ons:** paste a trusted Stremio-compatible manifest URL and click **Install**. HTTPS and loopback HTTP manifests are accepted. Installed add-ons show resource/type/catalog badges and manifest health, and can be enabled or disabled, reordered with **Move Up** / **Move Down**, or opened via **Configure** when the manifest advertises `behaviorHints.configurable`. Disabled add-ons stay installed and visible here but are skipped for Home, catalogs, streams and subtitles. Two official Stremio add-ons verified with this build:
  - **Public Domain Movies** — `https://caching.stremio.net/publicdomainmovies.now.sh/manifest.json` (public-domain film catalog and torrent streams; peer availability varies).
  - **OpenSubtitles v3** — `https://opensubtitles-v3.strem.io/manifest.json` (subtitle lookup for movies and series).

  These are third-party services and may change or disappear. Use media you have permission to access.
- **Movies / Series / See all:** genre chips sourced from add-on catalog metadata filter the active catalog through the `browse` action with `genre` and `skip`; **All** clears the filter and resets pagination. Pages with no genre metadata simply hide the chips.
- **Title → streams:** choosing a movie or episode lists its sources ranked by a pure-Blood stream engine. It parses resolution, source (Remux/BluRay/WEB-DL/etc.), HDR, codec, audio, file size, seeds/peers and cached hints; source cards show the parsed tags. **Stream safety** controls filtering: Balanced rejects cams/fakes/junk, Strict also rejects adult/archived/software junk, Off keeps all sources. Movie and episode detail views can mark a title **Watched / Unwatched**, and series episode views can **Mark Season Watched** for the visible episodes without clearing favorites or progress. **Play** on the stream picker starts the top-ranked source for your quality/safety preferences and keeps up to three further ranked sources as a fallback queue; Movie detail and Episode rows expose the same one-click entry point. If the player exits with an `ERROR` before any playback reaches 5 seconds, Bloodstream automatically advances to the next source (`Source 1 failed — trying next source (2/4)...`). It does not fall back after a manual Stop, after playback has passed 5 seconds, or on a normal finish; exhausting the queue shows a clear failure message. Early failed sources do not overwrite real resume progress.
- **Settings:** Theme (System, Dark or Light), Reduce motion (System, Full or Reduced), preferred resolution, Stream safety, next-episode autoplay, Audio language, Subtitle language (including Off to disable auto-subtitles), Subtitle delay, Download limit (Unlimited, 5, 10 or 25 MB/s), Upload limit (Unlimited, 250 KB/s, 1 or 5 MB/s), an optional Network interface field for binding torrent traffic (blank = automatic, e.g. `utun4` or `en0`), now-playing privacy, cache limit, Clear cache, **Export backup / Import backup**, and **Check for updates**. Limit, interface, language, delay, theme and motion changes persist in `settings.json` and apply to the next player launch. Theme and Reduce motion default to System and follow macOS appearance and the Reduce Motion accessibility setting, queried at startup with `/usr/bin/defaults` using fixed argv and no shell (falling back to dark and full motion if unavailable); Settings show the effective value, and older `light`/`reduce_motion` preferences migrate to explicit modes. Supported language codes are `eng`, `jpn`, `spa`, `fra`, `deu`, `kor`, `por`, `ita`, `rus`, `ara`, `zho`, or blank for the player default. When a language is set, the player adjusts mpv `alang`/`slang` (with aliases such as `eng,en`), sets `sid` to `no` for Off, and applies `sub-delay` in seconds; with subtitle language other than Off, the app best-effort queries subtitle add-ons and auto-attaches the best matching track when no manual subtitle was chosen (Find subtitles, Add subtitle file and Clear subtitle override it). **Export backup** writes an atomic versioned JSON bundle (`version: 1`, raw `settings` and `addons`, plus all library rows) to `~/Desktop/Bloodstream-Backup.json`. **Import backup** validates the bundle before touching the database, upserts library rows inside a SQLite transaction, then restores settings and add-ons. Reduce motion calms hover, press and transition motion across the app.
- **Updates:** Settings shows the installed version and a **Check for updates** button. It queries the public GitHub `releases/latest` feed for `Dachacho/bloodstream`, offers **Install & Relaunch** when a newer semantic version has an `arm64` zip asset, downloads it with fixed-argv `/usr/bin/curl` over HTTPS (protocol-restricted, size-capped), extracts with `/usr/bin/ditto`, verifies the bundle identifier, version, executable and `codesign --verify --deep --strict`, then stages it under `~/Library/Caches/Bloodstream/Updates/`. The running app exits and a detached copy of the staged helper waits for it, swaps the bundle with a `.update-backup` rollback copy, verifies again, and relaunches with `/usr/bin/open -n`. Drafts, prereleases, invalid tags, wrong asset names, lookalike hosts and failed signature checks are refused. The repository and releases must remain public for unauthenticated update checks; error states are shown inline in Settings and never log URLs or secrets.
- **Library:** Continue, Favorites, History and Calendar remain local-first. The trash action removes the title from the library; favorites and progress are preserved independently until then.
- In the player (mpv default bindings stay active in windowed mode): Space pauses, arrow keys seek, `f` toggles fullscreen, `#` cycles audio tracks, `j` cycles subtitles, `z` / `x` shift subtitle delay, `[` / `]` adjust playback speed, and `q` closes. During windowed playback, the macOS keyboard media keys (Play/Pause, Play, Pause and change playback position) control mpv through `MPRemoteCommandCenter`, and Control Center's Now Playing widget shows the title, elapsed time, duration and playback rate. Headless playback never initializes the MediaPlayer remote command center or Now Playing info and disables UI input bindings.

The visual system uses warm ink and vermilion accents, a hand-drawn canvas brand mark and film-gate loader, an equalizer/progress transport, condensed display type, and timed Home/poster transitions. Shelves use chevron paging because Blood's UI scroll is vertical.

## Add-ons and streams

The Blood add-on engine reads Cinemeta and installed manifests: string or object resources with per-resource type/ID-prefix matching, multiple catalogs per add-on, catalog names/extras/genres, search, genre and skip pagination. Unified search is available as `bloodstream-addons ROOT search "<query>" ""` (optional type filter `movie`/`series`) and returns deduplicated movie/series-tagged rows. Catalogs are fetched through `browse`; compatibility summaries come from `diagnose`/`doctor`; Home shelves come from the `home` action. Installed add-on metadata in `addons.json` records `enabled` and `configurable` flags and preserves array order as priority; `toggle` and `move` actions update it persistently. For configurable add-ons, a `configure_url` ending in `/configure` is derived only from HTTPS or loopback HTTP manifest URLs and opened through `/usr/bin/open` with fixed argv and no shell.

Streams support direct HTTP(S) URLs, magnet URLs, and info hashes with optional sources and file index. Raw stream hints populate seeds/peers, file size, filename, cached state, `notWebReady`, and `behaviorHints.proxyHeaders.request` (object or JSON-string maps). Header names/values with CR/LF/NUL or empty names are rejected; HTTP(S) playback applies User-Agent/Referer to dedicated mpv options and remaining headers as an array option. When a stream add-on provides only an info hash or trackerless magnet, Bloodstream adds four public BitTorrent trackers for peer discovery. Subtitle add-ons are queried on demand.

## Local data, caches, and network access

`~/Library/Application Support/Bloodstream/` holds the SQLite library (`library.sqlite`), installed add-on manifests, order and tokens (`addons.json`), and preferences (`settings.json`). These files can contain titles, source URLs and manifest tokens in plaintext. The app launches `bloodstream-player --stdin-config` and sends the source URL, playback position, subtitle, proxy headers and network controls as one bounded JSON object over stdin (64 KiB cap), so they do not appear in process arguments or logs. Header values are never logged, including with `BLOODSTREAM_DEBUG=1`. **Settings → Now-playing privacy** pauses new history writes and resume lookups for the current session; it does not erase earlier activity.

`~/Library/Caches/Bloodstream/Posters/` holds 320×480 poster textures, `Backdrops/` holds 1344×480 spotlight stills, and `Torrents/` holds libtorrent piece data. Torrent files persist per info hash. `~/Library/Caches/Bloodstream/Updates/` is transient staging for downloaded update archives and the extracted bundle; it is cleared before each install and removed after a successful swap. The default **Cache limit** is 2 GB, configurable to Unlimited, 512 MB, 1 GB, 2 GB, 5 GB or 10 GB. When over budget, Bloodstream removes the least-recently-modified torrent info-hash folders (never active playback) and oldest artwork files; LRU order uses filesystem modification time because Blood's std filesystem layer does not expose atime. Budget enforcement runs at startup, when opening Settings, after catalog loads and after playback stops. **Clear cache** requires a second confirmation while playback is stopped and deletes only these three cache folders; library and settings remain.

Update checks and downloads contact the public GitHub release feed and `github.com` release asset redirects only. `BLOODSTREAM_UPDATE_FEED` can override the feed solely when it points at a clean loopback HTTP(S) URL, which is used by local updater tests; production runs always use the fixed GitHub HTTPS feed. Update downloads are capped at 256 MiB and staging/verification are handled locally; no account, token or telemetry is involved.

`bloodstream-player` also accepts `--audio-lang`, `--sub-lang` (including `off`) and `--sub-delay-ms` (range -60000 to 60000 ms) in addition to the stdin JSON fields `audio_lang`, `sub_lang` and `sub_delay_ms`. Comma-separated language lists are accepted; unknown codes and control characters are rejected before libmpv starts.

Discovery, search, calendar and subtitle lookups send the relevant queries or title IDs to configured providers. Posters and stills load from remote image hosts. Torrent playback can expose your IP address and upload pieces to peers; DHT or the four fallback public trackers may be used for peer discovery. The app applies optional download/upload caps and an optional interface binding (both persisted in `settings.json`) and shows live peers, download speed and buffer state/percent in the playback footer from structured `STATS peers=… dl_kbps=… ul_kbps=… buf_pct=… state=…` lines. `bloodstream-player` accepts matching `--max-dl-kbps`, `--max-ul-kbps` and `--interface` flags; interface names are restricted to `[A-Za-z0-9._:-]+` and malformed values are rejected before libtorrent starts. No Bloodstream account, cloud library, analytics or telemetry is involved.

## Footprint & Benchmarks

Bloodstream compiles directly to native Apple Silicon binaries (Metal/AppKit UI + thin C++/ObjC++ bridge to `libmpv` and `libtorrent-rasterbar`) with **no Electron, no Chromium, no `WKWebView`, and no always-on background streaming daemon**.

### Measured on Apple Silicon (`Bloodstream.app`, self-contained)

| Component | Size | Cold Run | Peak RSS |
| :--- | ---: | ---: | ---: |
| `Bloodstream` (native UI shell, `--preview`) | **7.0 MB** | **50 ms** | **6.8 MB** |
| `bloodstream-addons` (add-on engine) | **864 KB** | **<10 ms** | **1.7 MB** |
| `bloodstream-posters` (poster/backdrop cache) | **1.4 MB** | — | — |
| `bloodstream-player` (headless `libmpv` fixture) | **577 KB** | **0.85 s** *(incl. playback)* | **53.6 MB** |
| **Total `Bloodstream.app`** | **88 MB** *(9.8 MB Blood + 78 MB bundled dylibs)* | — | — |

### Comparison vs. Harbor & Stremio Desktop (macOS)

> **Methodology note:** Bloodstream numbers above are **measured locally** on Apple Silicon (`du`, `ls`, `/usr/bin/time -l`). Harbor (`harborstremio/harbor`) and Stremio Desktop (macOS) numbers below are **reported / published ranges** from public benchmarks and release documentation — not side-by-side runs on the same machine. Live GUI browsing in Bloodstream with Metal + loaded poster textures uses more RAM than the 6.8 MB `--preview` baseline (typically ~30–70 MB).

```mermaid
xychart-beta
    title "Installed App Size on macOS (MB, lower is better)"
    x-axis ["Bloodstream (measured)", "Harbor (reported mid)", "Stremio Desktop (reported mid)"]
    y-axis "Size (MB)" 0 --> 450
    bar [88, 75, 400]
```

```mermaid
xychart-beta
    title "Typical Idle / Browsing RAM on macOS (MB, lower is better)"
    x-axis ["Bloodstream (est. live GUI)", "Harbor (reported mid)", "Stremio Desktop (reported mid)"]
    y-axis "RAM (MB)" 0 --> 400
    bar [50, 115, 350]
```

| Dimension | **Bloodstream** *(measured)* | **Harbor** *(reported)* | **Stremio Desktop macOS** *(reported)* |
| :--- | :--- | :--- | :--- |
| **Architecture** | Native **Blood** (Metal/AppKit) + thin C++/ObjC++ bridge | **Tauri** (Rust + React/TS in `WKWebView`) | **Chromium / WebEngine** + React + local server daemon |
| **Installed Size** | **88 MB** (self-contained, 0 Homebrew deps) | **~50–100 MB** | **~300–500 MB** |
| **Idle / Browsing RAM** | **6.8 MB** (`--preview`) / **~30–70 MB** live GUI | **~80–150 MB** | **~250–450 MB** |
| **Playback RAM** | **~54 MB** player process (360p fixture; scales with res/cache) | Low–moderate (`libmpv` + `WKWebView`) | **~500–800+ MB** |
| **Background Daemon** | **None** (player & torrent engine only run while watching) | Single Tauri/Rust app | Persistent local streaming server |
| **Account / Sync** | Account-free, local SQLite + JSON backup | Stremio ecosystem | Stremio account + cloud sync |
| **Platform** | macOS 15+ (Apple Silicon) | macOS, Windows, Linux | macOS, Windows, Linux |

## Build and test

Requirements: Apple Silicon, macOS 15 or later, Xcode Command Line Tools, Homebrew under `/opt/homebrew`, and Blood toolchain **0.0.22**. The Makefile exports `BLOOD_TOOLCHAIN=0.0.22` for every module. Override `BLOOD=...` if your Blood binary lives elsewhere, or prefix direct `blood` commands with `BLOOD_TOOLCHAIN=0.0.22`.

```sh
brew install pkgconf mpv libtorrent-rasterbar ffmpeg
make -j4
open Bloodstream.app
```

The build creates `Bloodstream.app` with four Blood executables, the icon and Info.plist, and signs it ad hoc. A plain `make -j4` development build loads Homebrew mpv and libtorrent dylibs at runtime. To make a self-contained app for Apple Silicon Macs without Homebrew, run:

```sh
make bundle   # build, copy mpv/libtorrent + transitive dylibs into Contents/Frameworks, rewrite @loader_path refs, re-sign
make dist     # bundle and create build/Bloodstream-0.1.0-arm64.zip
```

`make bundle` copies all non-system dylibs into `Bloodstream.app/Contents/Frameworks`, rewrites install names and references to `@loader_path` (removing `/opt/homebrew` and `/usr/local` references and rpaths), ad-hoc signs every bundled dylib and the app, and is safe to rerun. `make smoke` tests the bundled app. There is no Developer ID, notarization, sandbox or App Store packaging.

Run these targets separately; Blood owns each package's build store and does not tolerate concurrent builds in one package:

```sh
make check   # blood check + lint for app, addons, posters, player, scheduler, icon
make test    # Blood suites plus the offline libtorrent test
make -j4 smoke
```

`make test` covers SQLite library behavior including watched state and backup export/import round-trips, rollback safety and malformed-backup rejection, cache deletion and budget/LRU eviction with symlink safety, add-on manifest/catalog/browse/diagnostics/unified-search/stream parsing, subtitle lookup, stream ranking/safety parsing, updater semantic-version/feed/URL/argument policy and detached child spawning, poster/backdrop processing, player arguments, scheduler policy, icon generation, gallery layout, discovery filters, Home shelves and add-on manager logic, plus a loopback-only libtorrent seeder/reader with seeking and cancellation. `make smoke` verifies the signature, builds a fixture clip, plays it headlessly with a subtitle, runs the app's Continue/Favorites/torrent/History flow under `build/smoke/`, and renders deterministic UI preview sheets.

Useful development commands (run from the repo root; `--preview` writes into `build/`):

```sh
# Render deterministic UI sheets without network or touching real app data.
Bloodstream.app/Contents/MacOS/Bloodstream --preview

# Capture the live Home (or another room) using an isolated app home.
HOME="$PWD/build/demo" Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/home.png"
HOME="$PWD/build/demo" Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/settings.png" settings

# Select the first Movies catalog item during capture to inspect its stream picker.
HOME="$PWD/build/demo" Bloodstream.app/Contents/MacOS/Bloodstream --capture "$PWD/build/items.png" movie 0

# Read libmpv diagnostics on stderr while debugging playback.
BLOODSTREAM_DEBUG=1 Bloodstream.app/Contents/MacOS/bloodstream-player -- /absolute/path/video.mp4

# Launch the player from a stdin JSON config instead of argv.
printf '%s' '{"source":"/absolute/path/video.mp4","start":0,"start_set":false}' | Bloodstream.app/Contents/MacOS/bloodstream-player --stdin-config
```

`--capture` uses the HOME directory you provide. Captures and debug logs can contain private URLs.

## Implementation and boundaries

- `app/` — Blood UI shell (`view.blood`, `home.blood`, `spotlight.blood`, `panels.blood`, `gallery.blood`, `signal.blood`), state/event loop (`main.blood`, `controller.blood`, `model.blood`), stream intelligence (`ranking.blood`), in-app updater policy and swap helper (`update.blood`), cache budgeting (`cache_budget.blood`), playback progress (`play.blood`), image staging (`stage.blood`), SQLite library, cache cleanup, process supervision, preview/smoke harnesses and the `sql.sqlite` library.
- `addons/` — Blood Stremio-compatible engine: manifest/resource parsing, catalog extras and pagination, Home shelves, stream/subtitle normalization, compatibility diagnostics and fallback trackers. Network requests use `/usr/bin/curl` with fixed argv and no shell.
- `posters/` — Blood poster/backdrop downloader, BLAKE3-keyed cache, image decoding via `pkg/image`, resizing, scrim and cache pruning.
- `player/` — Blood player CLI, `--stdin-config` JSON validation, argument validation, mpv options (including proxy headers) and progress/status reporting. `scheduler/` — Blood piece-window/deadline policy shared with libtorrent.
- `icon/` — native icon art, tests and `.icns` assembly in Blood.
- `native/torrent.cpp` — libtorrent C++ API adapter: validated seekable piece reader that calls the Blood scheduler exports.
- `native/engine.mm` — narrow Objective-C++/AppKit/MediaPlayer bridge for libmpv stream callbacks, the macOS video-output run loop, windowed media-key commands and Now Playing metadata. The player package links AppKit, Foundation and MediaPlayer; headless mode skips MediaPlayer entirely. UI, ranking, buffering policy and add-on logic stay in Blood.

Current streaming-client boundaries: no Stremio account sync yet, no native Debrid account integrations, casting, Live TV, watch parties or full player HUD yet. Add-on `proxyHeaders` are supported for HTTP(S) streams; custom user-entered provider-auth headers are not yet exposed in Settings. Add-on manifests and metadata are untrusted network input handled best-effort; this is a local-first app, not a sandboxed security boundary. The player has not been benchmarked for 4K/HDR/high-refresh performance, and HTTP seeking depends on server range support.
