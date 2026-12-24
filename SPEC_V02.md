# Bloodstream v0.2 Feature Specification

This specification defines the post-v0.1 feature roadmap for **Bloodstream** (a local-first macOS streaming client written in Blood with a minimal C++/Objective-C++ bridge to libmpv and libtorrent-rasterbar).

It is structured as **independent, parallelizable workstreams** with explicit file ownership, data contracts, constraints, and test requirements so multiple workers can implement them cleanly.

---

## Global Rules & Constraints (Read Before Starting Any Task)

1. **Toolchain & Build Commands:**
   - Target Blood toolchain **`0.0.22`** (`BLOOD_TOOLCHAIN=0.0.22`). The repo currently pins `0.0.19` in `Makefile` and `*/package.blood`; **WS-0** migrates all pins to `0.0.22` first.
   - **Never run concurrent `blood` builds inside the same package directory** (`app/`, `addons/`, `posters/`, `player/`, `scheduler/`, `icon/`).
   - Always verify changes with:
     ```sh
     make check
     make test
     make smoke
     ```
2. **Architecture Boundaries:**
   - Keep UI, ranking, add-on logic, settings, library, and buffering policy in **Blood**.
   - Keep `native/engine.mm` and `native/torrent.cpp` minimal (only what requires libmpv, libtorrent, or AppKit/MediaPlayer frameworks).
   - Never invoke a shell (`sh -c`) for network or subprocess execution. Always pass fixed argv or stdin pipes.
3. **Backwards Compatibility:**
   - Existing `~/Library/Application Support/Bloodstream/settings.json`, `addons.json`, and `library.sqlite` files MUST load cleanly with sensible defaults when new fields/columns are absent.
   - All new JSON fields in `@derive(std.Json)` structs must have default values.
4. **No Regressions:**
   - Do not break `--preview`, `--capture`, `--smoke`, or `--headless` flows.

---

## Workstream Overview & Parallelization Map

| ID | Workstream | Primary Files | Dependencies |
| :--- | :--- | :--- | :--- |
| **WS-0** | Toolchain Migration (`0.0.19` → `0.0.22`) | `Makefile`, `*/package.blood`, `*/package.lock`, `README.md`, any affected `.blood` modules | None (run first) |
| **WS-1** | Release Hygiene & Self-Contained Packaging | `Makefile`, `Info.plist`, `LICENSE`, `scripts/bundle_dylibs.sh` | WS-0 |
| **WS-2** | Secure Player Launch (Stdin Config) & `proxyHeaders` | `addons/main.blood`, `app/model.blood`, `app/process.blood`, `app/controller.blood`, `player/cli.blood`, `player/main.blood`, `native/engine.mm` | WS-0 (coordinates with WS-4 on `player` options) |
| **WS-3** | Add-on Management (Enable/Disable, Reorder, `/configure`) | `addons/main.blood`, `addons/addons_tests.blood`, `app/model.blood`, `app/controller.blood`, `app/panels.blood` | WS-0 |
| **WS-4** | Playback Intelligence (Audio/Sub Prefs, Track Control, Auto-Play Best + Fallback) | `app/model.blood`, `app/controller.blood`, `app/play.blood`, `app/panels.blood`, `player/cli.blood`, `player/main.blood`, `native/engine.mm` | WS-0, WS-2 |
| **WS-5** | Torrent Observability & Network Controls | `native/torrent.h`, `native/torrent.cpp`, `native/engine.mm`, `player/cli.blood`, `player/main.blood`, `app/model.blood`, `app/controller.blood`, `app/panels.blood` | WS-0 |
| **WS-6** | Discovery & Library Enhancements (Unified Search, Filters, Watched State, Backup) | `addons/main.blood`, `app/library.blood`, `app/model.blood`, `app/controller.blood`, `app/panels.blood` | WS-0 |
| **WS-7** | macOS Native Polish (Media Keys, System Theme & Reduce Motion) | `native/engine.mm`, `app/model.blood`, `app/controller.blood`, `app/view.blood` | WS-0 |

> **Recommended Execution Order for Workers:**
> - **Wave 0 (First):** WS-0
> - **Wave 1 (Parallel, after WS-0 merges):** WS-1, WS-2, WS-3, WS-5
> - **Wave 2 (Parallel, after WS-2 merges):** WS-4, WS-6, WS-7

---

## WS-0: Toolchain Migration (`0.0.19` → `0.0.22`)

### Goal
Upgrade Bloodstream from Blood toolchain `0.0.19` to `0.0.22` cleanly before any feature workstreams branch off.

### Requirements
1. **Update Toolchain Pins:**
   - Update `BLOOD_TOOLCHAIN ?= 0.0.22` in `Makefile`.
   - Update `toolchain: "0.0.22"` in `app/package.blood`, `addons/package.blood`, `player/package.blood`, `posters/package.blood`, `scheduler/package.blood` (and align `icon/package.blood` if needed).
   - Refresh `package.lock` files if `blood` updates their format/hashes.
   - Update toolchain references in `README.md`.
2. **Fix Breaking Changes & Lints:**
   - Resolve any compiler, stdlib, or `blood lint` changes introduced between `0.0.19` and `0.0.22` across `app/`, `addons/`, `posters/`, `player/`, `scheduler/`, and `icon/`.
   - Keep existing behavior identical (do not mix feature work into this migration).
3. **Note New `0.0.22` Capabilities:**
   - If `0.0.22` changes `std.sys.Process` stdin/pipe APIs or `ui` APIs relevant to WS-2–WS-7, briefly note any updated signatures in commit/handoff notes for Wave 1 workers.

### Acceptance Criteria & Tests
- `grep -rn "0\.0\.19" Makefile README.md */package.blood` returns no matches.
- `make check && make test && make smoke` passes cleanly under Blood `0.0.22`.

---

## WS-1: Release Hygiene & Self-Contained Packaging

### Goal
Make `Bloodstream.app` portable across Apple Silicon Macs (macOS 15+) without requiring users to pre-install Homebrew `mpv` or `libtorrent-rasterbar`, and prepare the repo for a public `v0.1.0`/`v0.2.0` release.

### Requirements
1. **License:**
   - Add a `LICENSE` file at repo root (default to MIT unless specified otherwise by maintainer).
2. **Dylib Bundling Script (`scripts/bundle_dylibs.sh`):**
   - Copy non-system dylibs linked by `Bloodstream.app/Contents/MacOS/bloodstream-player` (starting from `/opt/homebrew/...` — specifically `libmpv`, `libtorrent-rasterbar`, and their transitive Homebrew dependencies) into `Bloodstream.app/Contents/Frameworks/`.
   - Rewrite install names and `@loader_path/../Frameworks/<lib>` references recursively using `install_name_tool`.
   - Re-sign all bundled `.dylib` files and `Bloodstream.app` ad-hoc (`codesign --force --sign -`).
   - Verify with `otool -L` that **no binary or bundled dylib** references `/opt/homebrew` or `/usr/local`.
3. **Makefile Targets:**
   - Add `make bundle` (runs `all` + `scripts/bundle_dylibs.sh`).
   - Add `make dist` (builds `build/Bloodstream-<version>-arm64.dmg` or `.zip` from the bundled `Bloodstream.app` using `hdiutil` or `ditto -c -k --keepParent`).
4. **Bundle Identifier:**
   - Keep `CFBundleShortVersionString` in `Info.plist` synced with release version (`0.2.0` when cutting v0.2).

### Acceptance Criteria & Tests
- `make bundle` succeeds and `codesign --verify --deep --strict Bloodstream.app` passes.
- `otool -L Bloodstream.app/Contents/MacOS/* Bloodstream.app/Contents/Frameworks/*.dylib` shows zero `/opt/homebrew` references.
- `make smoke` passes against the bundled `Bloodstream.app`.

---

## WS-2: Secure Player Launch (Stdin Config) & `proxyHeaders`

### Goal
1. Stop passing stream URLs, magnet links, and auth headers as CLI arguments (which leak to `ps`).
2. Support Stremio `behaviorHints.proxyHeaders` (`request` headers) so authenticated, debrid, and HLS/referer-gated add-on streams work out of the box.

### Requirements
1. **Add-on Stream Schema (`addons/main.blood` & `app/model.blood`):**
   - Parse `behaviorHints.proxyHeaders.request` (a JSON string map, e.g., `{"Referer": "...", "User-Agent": "...", "Authorization": "..."}`) and `behaviorHints.notWebReady` from Stremio stream responses.
   - Add `pub headers: Vec<Header>` (where `pub struct Header { pub name: str = "", pub value: str = "" }`) to `Item` in `app/model.blood` and the corresponding stream output struct in `addons/main.blood`.
   - Sanitize header names/values: reject CR (`\r`), LF (`\n`), NUL (`\0`), and empty names.
2. **Player Stdin JSON Mode (`player/cli.blood` & `player/main.blood`):**
   - Add `--stdin-config` flag to `player/cli.blood`.
   - When `--stdin-config` is passed, `bloodstream-player` reads a single UTF-8 JSON object from stdin (bounded to e.g. 64 KiB) matching:
     ```json
     {
       "source": "https://...",
       "cache": "/path/to/cache",
       "index": -1,
       "start": 0.0,
       "start_set": false,
       "title": "Movie Title",
       "subtitle": "",
       "headless": false,
       "headers": [{"name": "Referer", "value": "https://example.com"}]
     }
     ```
   - Keep existing CLI flags (`-- SOURCE`, `--start`, `--subtitle`, etc.) working for backwards compatibility, tests, and `make smoke`.
   - Validate `source`, `subtitle`, `index`, `start`, and `headers` with the same strict validation rules as CLI mode.
3. **Passing Headers to libmpv (`player/main.blood` & `native/engine.mm`):**
   - For HTTP/HTTPS sources with non-empty `headers`:
     - If `User-Agent` is present, set mpv option `user-agent`.
     - If `Referer` is present, set mpv option `referrer`.
     - Pass remaining headers via `http-header-fields` using `Player.list_option` (an `MPV_FORMAT_NODE_ARRAY` of `"Name: Value"` strings in `native/engine.mm`, avoiding comma-splitting issues in `mpv_set_option_string`).
   - Never log header values (including in `BLOODSTREAM_DEBUG=1` or error messages).
4. **App Subprocess Spawning (`app/process.blood` & `app/controller.blood`):**
   - Add `start_child_with_stdin(exe: str, args: Vec<str>, stdin_payload: str) -> Child` in `app/process.blood` that writes `stdin_payload` to the child's stdin pipe and immediately closes the write end (EOF).
   - Update playback launch in `app/controller.blood` to invoke `bloodstream-player --stdin-config` and pass the JSON payload over stdin.

### Acceptance Criteria & Tests
- Unit tests in `addons/addons_tests.blood`: parsing `behaviorHints.proxyHeaders.request`, rejecting CRLF injection in headers, missing `behaviorHints` defaults to empty.
- Unit tests in `player/cli_tests.blood`: parsing valid/invalid stdin JSON config, header sanitization, backwards compatibility with CLI args.
- Unit tests in `app/process_tests.blood`: `start_child_with_stdin` delivers payload and closes stdin cleanly.
- `make check && make test && make smoke` passes.

---

## WS-3: Add-on Management (Enable/Disable, Reorder, `/configure`)

### Goal
Give users practical control over installed add-ons without having to uninstall and re-paste URLs.

### Requirements
1. **Persistent Add-on Metadata (`addons/main.blood`):**
   - Extend stored entries in `addons.json` with:
     - `enabled: bool = true` (default `true` when missing for backwards compatibility)
     - `configurable: bool = false` (derived from `manifest.behaviorHints.configurable == true`)
   - Preserve array order in `addons.json` as the explicit priority order for Home shelves, catalog browsing, stream aggregation, and subtitle lookup.
   - Skip `enabled == false` add-ons in `home`, `browse`, `streams`, `subtitles`, and `search` actions, while still returning them in `list` / `diagnose`.
2. **New `bloodstream-addons` CLI Actions (`addons/main.blood`):**
   - `toggle <root> <manifest_url>` — flips `enabled` and saves `addons.json`.
   - `move <root> <manifest_url> <up|down>` — swaps position in `addons.json` (clamped at bounds).
   - `configure-url <manifest_url>` (or include `configure_url: str` in `list` output): derives `<base>/configure` by replacing trailing `/manifest.json` with `/configure` when `configurable == true` (only for `https://` or loopback `http://`).
3. **App UI & State (`app/model.blood`, `app/controller.blood`, `app/panels.blood`):**
   - Add `enabled: bool = true` and `configure_url: str = ""` to `Item` (for add-on list items).
   - Add `Msg` variants: `ToggleAddon(u64)`, `MoveAddon { index: u64, up: bool }`, `ConfigureAddon(u64)`.
   - In the Add-ons room (`app/panels.blood`), show per-addon controls:
     - Enable / Disable toggle
     - Move Up / Move Down buttons
     - "Configure" button (shown only when `configure_url` is non-empty; opens URL in default macOS browser via `/usr/bin/open` with validated `https://` or loopback `http://` URL — never via shell).

### Acceptance Criteria & Tests
- Unit tests in `addons/addons_tests.blood`:
  - Loading legacy `addons.json` without `enabled` defaults to `enabled: true`.
  - Disabled add-ons are excluded from `home`, `browse`, `streams`, `subtitles`.
  - `move` up/down reorders persistently and handles boundaries safely.
  - `configure_url` derivation rejects non-HTTP(S) schemes.
- `make check && make test && make smoke` passes.

---

## WS-4: Playback Intelligence (Audio/Sub Prefs, Track Control, Auto-Play Best + Fallback)

### Goal
Reduce friction between clicking a title and watching it in the user's preferred language, and recover automatically when a chosen stream fails to start.

### Requirements
1. **Language Preferences (`app/model.blood`, `app/controller.blood`, `app/panels.blood`):**
   - Extend `Preferences` in `app/model.blood` (saved in `settings.json`):
     - `pub audio_lang: str = "eng"` (ISO 639-2/B or common codes: `eng`, `jpn`, `spa`, `fra`, `deu`, `kor`, `por`, `ita`, `rus`, `ara`, `zho`, or `""` for default)
     - `pub sub_lang: str = "eng"` (same list, plus `"off"` to disable auto-subtitles)
     - `pub sub_delay_ms: i64 = 0` (optional default offset, or adjustable per playback)
   - Expose Audio Language and Subtitle Language selectors in the Settings room.
2. **Pass Language Preferences to mpv (`player/cli.blood`, `player/main.blood`):**
   - Add `audio_lang: str = ""` and `sub_lang: str = ""` to player `Options` (both CLI flags `--audio-lang` / `--sub-lang` and stdin JSON from WS-2).
   - In `player/main.blood`:
     - If `audio_lang` is non-empty, set mpv `alang` (e.g., `"eng,en"`).
     - If `sub_lang == "off"`, set `sid` to `"no"`; otherwise if non-empty, set `slang` (e.g., `"eng,en"`).
   - Auto-select best matching external subtitle from subtitle add-on results when `sub_lang != "off"` and no manual subtitle was chosen.
3. **One-Click "Play Best" & Automatic Stream Fallback (`app/model.blood`, `app/controller.blood`, `app/play.blood`, `app/panels.blood`):**
   - Add `Msg.PlayBest` and a primary **"Play"** button on Movie detail and Episode rows (alongside the ranked stream list).
   - `PlayBest` picks the top-ranked stream (respecting `prefs.quality` and `prefs.safety`) and stores the remaining ranked candidates as a fallback queue (up to top 3 candidates).
   - **Fallback Rule:** If `bloodstream-player` exits with an `ERROR` *before* playback reaches `position > 5.0` seconds (i.e., failed to connect, dead torrent metadata timeout, HTTP 403/404/5xx), automatically try the next candidate in the fallback queue and update `state.status` (e.g., `"Source 1 failed — trying next source (2/3)..."`).
   - Do **not** auto-fallback if the user manually stopped playback (`Msg.Stop`) or if playback succeeded past 5 seconds and exited normally.
4. **In-Player Keyboard Hints:**
   - Ensure mpv default bindings for audio track cycling (`#`), subtitle cycling (`j`), subtitle delay (`z` / `x`), and playback speed (`[` / `]`) remain active in windowed mode, and document them in the player status bar / README.

### Acceptance Criteria & Tests
- Unit tests in `app/ranking_tests.blood` / `app/controller` tests: fallback queue selection, stopping fallback on user stop, stopping fallback after >5s playback, exhausting queue surfaces clear error.
- Unit tests in `player/cli_tests.blood`: `--audio-lang`, `--sub-lang`, and `"off"` handling.
- `make check && make test && make smoke` passes.

---

## WS-5: Torrent Observability & Network Controls

### Goal
Give users visibility while torrents buffer and basic bandwidth/network safety controls.

### Requirements
1. **Structured Buffering Stats (`native/torrent.cpp`, `player/main.blood`, `app/controller.blood`):**
   - Keep `STATS` stdout lines from `bloodstream-player` parseable and lightweight (e.g., `STATS peers=12 dl_kbps=4200 ul_kbps=180 buf_pct=65 state=buffering`).
   - Update `app/controller.blood` to parse `STATS` lines during active playback and display live peer count, download speed, and buffer state in the app's playback banner / status area.
2. **Bandwidth Limits & Network Interface Binding (`native/torrent.h`, `native/torrent.cpp`, `native/engine.mm`, `player/cli.blood`, `player/main.blood`, `app/model.blood`):**
   - Extend `Preferences` in `app/model.blood`:
     - `pub max_dl_kbps: u64 = 0` (`0` = unlimited)
     - `pub max_ul_kbps: u64 = 0` (`0` = unlimited)
     - `pub net_interface: str = ""` (empty = default/all; e.g., `"utun4"` or `"en0"` for VPN binding)
   - Pass these via player options (stdin JSON + optional CLI flags `--max-dl-kbps`, `--max-ul-kbps`, `--interface`) into `bs_load` / `Torrent` constructor.
   - In `native/torrent.cpp`, apply libtorrent `settings_pack`:
     - `download_rate_limit` (`max_dl_kbps * 1024`) when `> 0`
     - `upload_rate_limit` (`max_ul_kbps * 1024`) when `> 0`
     - `outgoing_interfaces` and `listen_interfaces` bound to `net_interface` when non-empty (validate interface name characters: `[A-Za-z0-9._:-]+`, reject invalid input with clear error).
   - Expose rate-limit presets (Unlimited, 5 MB/s, 10 MB/s, 25 MB/s for DL; Unlimited, 250 KB/s, 1 MB/s, 5 MB/s for UL) and an optional Interface text field in Settings.

### Acceptance Criteria & Tests
- C++ offline test in `tests/torrent_offline_test.cpp`: verify `Torrent` initializes cleanly with non-zero rate limits and rejects malformed interface strings.
- Blood tests in `player/cli_tests.blood`: validate `--max-dl-kbps`, `--max-ul-kbps`, `--interface`.
- `make check && make test && make smoke` passes.

---

## WS-6: Discovery & Library Enhancements (Unified Search, Filters, Watched State, Backup)

### Goal
Improve day-to-day browsing and give users ownership over their local-first library data.

### Requirements
1. **Unified Search (`addons/main.blood`, `app/controller.blood`, `app/panels.blood`):**
   - Add a `search` action to `bloodstream-addons`: `bloodstream-addons <root> search "<query>" ""` that fans out to Cinemeta + all enabled add-on catalogs declaring the `search` extra, deduplicating by `(type, id)` and grouping or tagging results by type (`movie` / `series`).
   - Make the top search bar query across both Movies and Series by default (with optional type filter pills: All / Movies / Series).
2. **Catalog Genre Filter (`app/model.blood`, `app/controller.blood`, `app/panels.blood`):**
   - Surface genres already parsed by `addons/main.blood` as selectable filter chips on Movies / Series / See All pages, passing the selected genre to `bloodstream-addons browse`.
3. **Watched / Unwatched Toggle (`app/library.blood`, `app/model.blood`, `app/controller.blood`, `app/panels.blood`):**
   - Add `library_set_finished(path: str, key: str, title: str, data: str, finished: bool) -> bool` in `app/library.blood`.
   - Allow marking any movie or episode as Watched / Unwatched directly from detail pages (updates `finished` without deleting `favorite` status).
   - Add "Mark Season Watched" action on series detail views.
4. **Local Backup Export & Import (`app/library.blood`, `app/controller.blood`, `app/panels.blood`):**
   - Add a pure-Blood export/import helper that serializes a single JSON bundle (`bloodstream-backup-v1.json`) containing:
     - `version: 1`
     - `settings` (`settings.json`)
     - `addons` (`addons.json`)
     - `library` (all rows from `library.sqlite`)
   - Export writes atomically (write temp file + rename) to `~/Desktop/Bloodstream-Backup.json` (or user-chosen path).
   - Import validates schema version and merges/restores safely without corrupting existing DB on parse failure (using SQLite transaction).
   - Add **Export backup** and **Import backup** buttons in Settings.

### Acceptance Criteria & Tests
- Unit tests in `app/library_tests.blood`: `library_set_finished` preserves `favorite`, round-trip backup export/import restores all rows, malformed backup file leaves existing DB untouched.
- Unit tests in `addons/addons_tests.blood`: unified `search` deduplication and disabled-addon skipping.
- `make check && make test && make smoke` passes.

---

## WS-7: macOS Native Polish (Media Keys, System Theme & Reduce Motion)

### Goal
Make Bloodstream feel like a first-class macOS citizen rather than a bare wrapper around mpv.

### Requirements
1. **macOS Media Keys & Now Playing (`native/engine.mm`):**
   - Link `MediaPlayer.framework` in `Makefile` (`-framework MediaPlayer`).
   - In `native/engine.mm` (windowed mode only):
     - Register `MPRemoteCommandCenter` handlers for `togglePlayPauseCommand`, `playCommand`, `pauseCommand`, `changePlaybackPositionCommand` forwarding to mpv (`cycle pause`, `set pause no`, `set pause yes`, `seek <pos> absolute`).
     - Update `MPNowPlayingInfoCenter.defaultCenter.nowPlayingInfo` with title, duration, elapsed playback time, and playback rate when properties change.
     - Clean up handlers and clear `nowPlayingInfo` in `bs_destroy()`.
2. **System Appearance & Reduce Motion Auto-Follow (`app/model.blood`, `app/controller.blood`, `app/view.blood`):**
   - Extend `Preferences.theme` (or add `theme_mode: u64 = 0`: `0 = System`, `1 = Dark`, `2 = Light`, keeping backwards compatibility with legacy `light: bool`).
   - Add `motion_mode: u64 = 0`: `0 = System`, `1 = Full`, `2 = Reduced` (keeping backwards compatibility with legacy `reduce_motion: bool`).
   - Query macOS system defaults (`AppleInterfaceStyle` for dark/light and `com.apple.universalaccess` `reduceMotion` for reduced motion) at startup when mode is `System`.

### Acceptance Criteria & Tests
- `make check && make test && make smoke` passes (headless mode MUST NOT touch `MPRemoteCommandCenter` or require a GUI session).
- Manual verification on macOS 15: pressing keyboard Play/Pause toggles mpv playback while another app is focused; Now Playing widget in Control Center shows current title and progress.

---

## Worker Handoff Checklist

Before marking any workstream complete, each worker must verify:
1. `make check` exits 0 with no new warnings.
2. `make test` exits 0 with new unit tests covering the added behavior and edge cases.
3. `make smoke` exits 0 (including `codesign --verify`, headless playback, offline torrent test, and `--preview`).
4. `README.md` is updated if any new CLI flags, settings, or build targets were introduced.
5. `git status` contains no stray build artifacts (`build/`, `.blood/`, `*.o`, `*.a`).
