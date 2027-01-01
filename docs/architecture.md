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

---

## Thumbnail & Media Pipeline

- **Single-Draw-Call Thumbnail Grid:** Vulkan `SAMPLER_2D_ARRAY` texture holding 255 GPU slots (`512px` max dimension) with 4-level edge-padded sRGB mipmaps.
- **Multi-Lane Worker Pool:** Separate fast and heavy-file worker lanes (`src/media/thumb_cache.cpp`, `src/media/thumb_generator.cpp`) keep quick image/cache loads responsive while large PDFs, videos, or uncached folders process in the background.
- **Disk Cache:** Generated thumbnails are cached under `~/.epsydo/thumbs/`.
- **Per-Type Generators:**
  - **Images:** Direct decode with EXIF auto-orientation and sRGB resize (`src/media/image_io.cpp`).
  - **Video:** In-process `libav*` frame extraction for thumbnails and silent 24 fps hover playback (`src/media/media_decode.cpp`) with zero child processes.
  - **Audio:** 2-second FFT neon waveform thumbnails and 30 fps audio-synced hover playback supporting up to 16 discrete channels (`src/media/audio_waveform.cpp`).
  - **PDF:** Native OS PDF page-1 rendering with fallback to shell thumbnails.
  - **Folders & Other Files:** Multi-item folder collage thumbnails and isolated system shell thumbnails/icons.

---

## File Utilities & Metadata

- **Visual Similarity Cleanup (`src/media/similar_images.cpp`):** Multi-threaded 128-bit perceptual dHash clustering for resized copies, format duplicates, and near-identical images. A copy is only marked redundant when it directly matches a kept image (no transitive chaining).
- **Exact Duplicate Finder (`src/explorer/batch_ops_controller.cpp`):** Multi-core size-grouped SHA-256 checksum scan with batched Recycle Bin cleanup (keeping the oldest copy).
- **Safe Deletion (`src/core/delete_plan.cpp`):** Link-aware delete planning (symlinks, junctions, `.lnk` shortcuts) that operates on links by default with an explicit option to also delete safe link targets, and prompts before permanent deletion when no Recycle Bin is available.
- **Favorites & Batch Move (`src/core/favorites.cpp`):** Stored in `~/.epsydo/favorites.txt` with atomic writes and load-failure protection; batch move preserves insertion order and original file timestamps.
- **Metadata Inspector (`src/media/metadata.cpp`):** Live-updating viewer parsing file details, PNG text/AI chunks (`tEXt`, `zTXt`, `iTXt`, `eXIf`), JPEG/WebP EXIF/GPS/XMP/`UserComment`, GIF comments, and BMP headers.

---

## Configuration & Storage Paths

All user data lives under `~/.epsydo/`:

- `~/.epsydo/settings.ini` — per-folder view layout, tile size, sort order, captions, chrome visibility, and sidebar width, plus named multi-profile defaults (`[defaults.normal]`, etc.)
- `~/.epsydo/favorites.txt` — newline-separated favorite file paths
- `~/.epsydo/thumbs/` — persistent 512px PNG thumbnail cache
- `~/.epsydo/bin/` — target directory for `epsydo install`

---

## Source Layout

The codebase is organized into clear, decoupled layers so reusable UI controls, core services, and media engines stay independent of the File Explorer application shell:

- `src/main.cpp` — entry point and multi-window event loop
- `src/core/` — platform-independent file/data services (no UI or GPU dependencies):
  - `folder_index.{hpp,cpp}`, `folder_watcher.hpp`, `file_utils.{hpp,cpp}`, `item_selection.{hpp,cpp}`
  - `delete_plan.{hpp,cpp}`, `favorites.{hpp,cpp}`, `settings.{hpp,cpp}`, `install.hpp`, `logging.{hpp,cpp}`, `progress_task.hpp`
  - `compressed_file.{hpp,cpp}`, `zip_file.{hpp,cpp}`, `libarchive_file.{hpp,cpp}`
- `src/media/` — decoding, thumbnails, art compositing, and playback:
  - `image_io.{hpp,cpp}`, `image_prefetcher.{hpp,cpp}`, `animation_player.{hpp,cpp}`, `media_decode.{hpp,cpp}`, `audio_waveform.{hpp,cpp}`
  - `thumb_cache.{hpp,cpp}`, `thumb_generator.{hpp,cpp}`, `text_rasterizer.{hpp,cpp}`, `metadata.{hpp,cpp}`, `similar_images.{hpp,cpp}`, `slideshow_controller.{hpp,cpp}`
  - `media_art.{hpp,cpp}`, `media_art_compositor.{hpp,cpp}`, `media_art/*`, `media_metadata_cache.hpp`
- `src/ui/` — generic, graphics-backend-independent UI toolkit & controls (communicates with windows through `IUiWindowHost`; zero Filament/Vulkan includes):
  - Core & theming: `theme.{hpp,cpp}`, `layout_manager.hpp`, `container_layouts.{hpp,cpp}`, `ui_control.{hpp,cpp}`, `ui_window.{hpp,cpp}`, `window_helpers.hpp`, `ui_input_router.{hpp,cpp}`, `ui_icons.{hpp,cpp}`, `ui_primitives.hpp`, `ui_font.{hpp,cpp}`, `ui_text_input.{hpp,cpp}`, `ui_window_host.hpp`
  - Reusable controls: `ui_button.{hpp,cpp}`, `ui_title_bar.{hpp,cpp}`, `ui_text_area.{hpp,cpp}`, `ui_tab_bar.{hpp,cpp}`, `ui_address_bar.{hpp,cpp}`, `ui_breadcrumb_bar.{hpp,cpp}`, `ui_search_box.{hpp,cpp}`, `ui_toolbar.{hpp,cpp}`, `ui_dropdown_menu.{hpp,cpp}`, `ui_tree_view.{hpp,cpp}`, `ui_split_pane.{hpp,cpp}`, `ui_scrollbar.{hpp,cpp}`, `ui_status_bar.{hpp,cpp}`, `ui_window_frame.{hpp,cpp}`, `ui_menu.{hpp,cpp}`, `modal_dialog.{hpp,cpp}`
  - Overlays: `ui_overlay.hpp`, `ui_overlay_stack.{hpp,cpp}`, `hud_overlay.{hpp,cpp}`, `toast_overlay.{hpp,cpp}`, `dropdown_overlay.{hpp,cpp}`, `modal_overlay.{hpp,cpp}`, `context_menu_overlay.{hpp,cpp}`
- `src/gfx/` — Filament/Vulkan rendering backend (isolates all Filament engine, swapchain, material, and GPU buffer code from `src/ui/` and `src/explorer/`):
  - `filament_runtime.{hpp,cpp}`, `filament_window_surface.{hpp,cpp}`, `filament_image_quad.{hpp,cpp}`, `filament_thumb_array.{hpp,cpp}`, `filament_helpers.hpp`
- `src/explorer/` — File Explorer & Image Viewer application composition:
  - Runtime & windowing: `explorer_types.hpp`, `thumb_grid_types.hpp`, `explorer_app.{hpp,cpp}`, `shell_nav_store.{hpp,cpp}`, `explorer_window.{hpp,cpp}`, `text_viewer_window.{hpp,cpp}`, `window_renderer.{hpp,cpp}`, `tile_overlays.{hpp,cpp}`, `explorer_input.cpp`, `explorer_context_menu.{hpp,cpp}`
  - Controllers: `navigation_controller.{hpp,cpp}`, `thumb_grid_controller.{hpp,cpp}`, `image_view_controller.{hpp,cpp}`, `filter_controller.{hpp,cpp}`, `favorites_controller.{hpp,cpp}`, `file_ops_controller.{hpp,cpp}`, `batch_ops_controller.{hpp,cpp}`, `command_router.{hpp,cpp}`, `modal_controller.{hpp,cpp}`, `hover_preview_player.{hpp,cpp}`
  - View modes: `view_mode/{view_mode.hpp,explorer_view_mode,image_view_mode,empty_folder_view_mode}.{hpp,cpp}`
- `src/platform/` — OS abstraction boundary (`platform.hpp`) and platform implementations (`win32_*.{hpp,cpp}`)
- `materials/*.mat` — Filament shader materials (`image`, `thumb_grid`, `ui`)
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
