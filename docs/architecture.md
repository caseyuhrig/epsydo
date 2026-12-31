# epsydo Technical Architecture & Specification

This document covers the internal architecture, rendering pipeline, media/thumbnail processing, file utility algorithms, storage paths, and build dependencies behind `epsydo`.

---

## Tech Stack

- **Language:** C++20
- **Graphics:** Vulkan via [Google Filament](https://github.com/google/filament) (`v1.81.1`)
- **Windowing:** [GLFW](https://www.glfw.org/)
- **Text Shaping & Glyph Atlas:** [Cobbletext](https://github.com/chfoo/cobbletext) (FreeType + HarfBuzz + ICU)
- **Media Decoding:** Statically linked in-process [FFmpeg](https://ffmpeg.org/) (`libavcodec`, `libavformat`, `libavutil`, `libswscale`, `libswresample`, `dav1d`), `stb_image`, and `libwebp`

---

## Rendering & UI Pipeline

- **Shared Vulkan Engine:** A single Filament Vulkan engine is shared across all borderless Explorer and Image View windows, allowing zero-copy GPU thumbnail handoff during tab tear-off and cross-window tab docking.
- **Color Accuracy & Frame Pacing:** Linear-to-sRGB output without tone-mapping distortion, mipmapped image sampling, double-buffered window swaps, and VBlank sync for flicker-free resizing.
- **Image View Zoom Model:** In windowed mode, mouse-wheel scrolling scales the floating borderless window up to monitor bounds before transitioning to cursor-anchored inner pixel zoom (`100%`–`1600%`, or `25%`–`1600%` on a solid black backdrop).
- **Notifications & Modals:** Themed Vulkan modals (Rename, Delete with link-target detection, New Folder, confirmation prompts), a 5-tone toast overlay (Info, Positive, Warning, Danger, Custom) with distinct chimes, and a toggleable HUD status pill.
- **System Integration:** Automatic light/dark system theme tracking, live folder watching, resizable OS shell navigation tree (Quick Access, drives, lazy-loaded folders), and built-in `install`/`uninstall` commands managing `~/.epsydo/bin`, user `PATH`, file associations, and shell context-menu entries.

See [ui.md](ui.md) for the planned unified Vulkan UI toolkit refactor (`src/ui/`).

---

## Thumbnail & Media Pipeline

- **Single-Draw-Call Thumbnail Grid:** Vulkan `SAMPLER_2D_ARRAY` texture holding 255 GPU slots (`512px` max dimension) with 4-level edge-padded sRGB mipmaps.
- **Multi-Lane Worker Pool:** Separate fast and heavy-file worker lanes (`src/thumb_cache.cpp`, `src/thumb_generator.cpp`) keep quick image/cache loads responsive while large PDFs, videos, or uncached folders process in the background.
- **Disk Cache:** Generated thumbnails are cached under `~/.epsydo/thumbs/`.
- **Per-Type Generators:**
  - **Images:** Direct decode with EXIF auto-orientation and sRGB resize (`src/image_io.cpp`).
  - **Video:** In-process `libav*` frame extraction for thumbnails and silent 24 fps hover playback (`src/media_decode.cpp`) with zero child processes.
  - **Audio:** 2-second FFT neon waveform thumbnails and 30 fps audio-synced hover playback supporting up to 16 discrete channels (`src/audio_waveform.cpp`).
  - **PDF:** Native OS PDF page-1 rendering with fallback to shell thumbnails.
  - **Folders & Other Files:** Multi-item folder collage thumbnails and isolated system shell thumbnails/icons.

---

## File Utilities & Metadata

- **Visual Similarity Cleanup (`src/similar_images.cpp`):** Multi-threaded 128-bit perceptual dHash clustering for resized copies, format duplicates, and near-identical images. A copy is only marked redundant when it directly matches a kept image (no transitive chaining).
- **Exact Duplicate Finder (`src/explorer_batch.cpp`):** Multi-core size-grouped SHA-256 checksum scan with batched Recycle Bin cleanup (keeping the oldest copy).
- **Safe Deletion (`src/delete_plan.cpp`):** Link-aware delete planning (symlinks, junctions, `.lnk` shortcuts) that operates on links by default with an explicit option to also delete safe link targets, and prompts before permanent deletion when no Recycle Bin is available.
- **Favorites & Batch Move (`src/favorites.cpp`):** Stored in `~/.epsydo/favorites.txt` with atomic writes and load-failure protection; batch move preserves insertion order and original file timestamps.
- **Metadata Inspector (`src/metadata.cpp`):** Live-updating viewer parsing file details, PNG text/AI chunks (`tEXt`, `zTXt`, `iTXt`, `eXIf`), JPEG/WebP EXIF/GPS/XMP/`UserComment`, GIF comments, and BMP headers.

---

## Configuration & Storage Paths

All user data lives under `~/.epsydo/`:

- `~/.epsydo/settings.ini` — per-folder view layout, tile size, sort order, captions, chrome visibility, and sidebar width, plus named multi-profile defaults (`[defaults.normal]`, etc.)
- `~/.epsydo/favorites.txt` — newline-separated favorite file paths
- `~/.epsydo/thumbs/` — persistent 512px PNG thumbnail cache
- `~/.epsydo/bin/` — target directory for `epsydo install`

---

## Source Layout

- `src/main.cpp`, `src/shared_runtime.{hpp,cpp}`, `src/explorer_window.{hpp,cpp}` — application lifecycle, shared Vulkan runtime, multi-window coordinator
- `src/window_renderer.{hpp,cpp}`, `src/explorer_ui.{hpp,cpp}`, `src/explorer_theme.{hpp,cpp}` — Filament rendering, Explorer chrome, system theming
- `src/thumb_grid_controller.{hpp,cpp}`, `src/navigation_controller.{hpp,cpp}`, `src/filter_controller.{hpp,cpp}` — thumbnail grid/gallery, tabs/nav tree, search & filtering
- `src/image_view_controller.{hpp,cpp}`, `src/favorites_controller.{hpp,cpp}`, `src/image_io.{hpp,cpp}`, `src/image_prefetcher.{hpp,cpp}` — Image View, favorites sync, decoding, animation, neighbor pre-decoding
- `src/command_router.{hpp,cpp}`, `src/explorer_input.cpp`, `src/modal_controller.{hpp,cpp}`, `src/modal_dialog.{hpp,cpp}`, `src/toast_overlay.{hpp,cpp}` — input callbacks, command/context-menu routing, modals, notifications
- `src/thumb_cache.{hpp,cpp}`, `src/thumb_generator.{hpp,cpp}` — multi-lane thumbnail workers and providers
- `src/media_decode.{hpp,cpp}`, `src/audio_waveform.{hpp,cpp}` — static FFmpeg decoding and FFT waveform rendering
- `src/file_ops_controller.{hpp,cpp}`, `src/batch_ops_controller.{hpp,cpp}`, `src/delete_plan.{hpp,cpp}`, `src/item_selection.{hpp,cpp}`, `src/similar_images.{hpp,cpp}` — file ops, selection, delete planning, duplicate/similarity/archive tools
- `src/folder_index.{hpp,cpp}`, `src/folder_watcher.{hpp,cpp}`, `src/favorites.{hpp,cpp}`, `src/settings.{hpp,cpp}`, `src/metadata.{hpp,cpp}` — indexing, persistence, metadata parsing
- `src/platform.hpp`, `src/platform/win32_*.cpp` — OS abstraction boundary and Win32 implementation
- `materials/*.mat` — Filament shader materials (`image`, `thumb_grid`, `star`, `hud`, `ui`)
- `tests/data_safety_tests.cpp` — automated tests for selection, link-safe deletion, favorites/settings durability, PATH install, and similar-image grouping

---

## Build Details & Dependencies

### vcpkg Manifest (`vcpkg.json`)
Installed automatically on CMake configure via `VCPKG_ROOT`:
- `glfw3`, `stb`, `libwebp`
- `freetype`, `harfbuzz`, `icu`, `ms-gsl`, `boost-container-hash`
- `ffmpeg` (`avcodec`, `avformat`, `swscale`, `swresample`, `dav1d`, `zlib`)

### CMake `FetchContent`
- **Google Filament (`v1.81.1`)** — fetched automatically on first configure (or set `FILAMENT_ROOT` to reuse an existing x64 SDK).
- **Cobbletext** — fetched and compiled statically.

### Build & Test Commands
- **Native (PowerShell / cmd):** `cmake --preset windows-x64 && cmake --build --preset release` → outputs `build\Release\epsydo.exe`
- **WSL2:** `./build.sh` stages sources to `%LOCALAPPDATA%\epsydo-build`, builds an x64 binary with `cmake.exe`, and copies `epsydo.exe` to the repo root.
- **Tests:** `./build.sh --test` builds and runs `tests/data_safety_tests.cpp` against a temporary profile (note: Recycle Bin tests leave a few tiny `epsydo-test-*` items in the Recycle Bin).
