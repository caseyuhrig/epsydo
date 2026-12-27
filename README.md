<p align="center">
  <img src="assets/epsydo.png" alt="epsydo icon" width="128" height="128" />
</p>

<h1 align="center">epsydo</h1>

<p align="center">
  <strong>A fast, handy Windows 11 file explorer, file utility, and image/media viewer.</strong><br />
  <sub>Built in C++20 on Vulkan (<a href="https://github.com/google/filament">Google Filament</a>), <a href="https://www.glfw.org/">GLFW</a>, <a href="https://github.com/chfoo/cobbletext">Cobbletext</a>, and static in-process <a href="https://ffmpeg.org/">FFmpeg</a> — shipped as a single standalone executable.</sub>
</p>

---

## Features

### Windows 11 File Explorer
- **Borderless multi-tab Explorer** — Windows 11-styled Vulkan UI with automatic light/dark system theme tracking, FreeType + HarfBuzz + ICU text shaping (via Cobbletext), drag-to-reorder tabs, **drag tear-off** into new windows, and **cross-window tab docking** with zero-copy GPU thumbnail handoff. Press `N` / `F9` for Minimal mode.
- **Native Shell navigation & live browsing** — resizable Windows Shell navigation tree sidebar (Quick Access, drives, lazy-loaded folders), clickable breadcrumbs (middle-click opens in a new tab), Back/Forward history (`Alt+Left` / `Alt+Right` or mouse buttons), live folder watching (`ReadDirectoryChangesW`), and instant filename search (`Ctrl+F` or `/`).
- **Grid & Justified Gallery layouts** — toggle between Uniform Grid and aspect-ratio-preserving **Justified Gallery** (`G`), resize tiles smoothly from `96px` to `512px` (`Ctrl+Wheel`, `+` / `-`, or View presets), toggle filename captions (`C`), and sort by **Last Modified** (newest first) or **Name** (natural order).
- **Rich filtering** — filter by **media type** (All, Images, Videos, Animated, Folders), **orientation** (Landscape, Portrait, Square), **dominant color** (9 color swatches), or **Favorites Only** (`F`).
- **Per-folder settings persistence** — saves view layout, tile size, sort order, captions, chrome visibility, and sidebar width independently per folder in `~/.epsydo/settings.ini` with named multi-profile defaults (`[defaults.normal]`, etc.).

### Image & Media Viewer
- **Separate lightweight Image View windows** — opening an image from Explorer spawns an independent borderless Image View window on top while keeping Explorer open underneath; opening a file directly launches straight into Image View.
- **Hardware-accelerated Vulkan rendering** — Filament rendering with mipmaps, accurate linear-to-sRGB output (no tone-mapping distortion), double-buffered window swaps, and DWM VBlank sync for flicker-free resizing. When the graphics card is full, textures go in normal memory instead.
- **Floating window scaling & pixel zoom** — in windowed mode, scrolling the mouse wheel smoothly scales the floating borderless window up to monitor bounds before transitioning into cursor-anchored inner pixel zoom (`100%`–`1600%`, or `25%`–`1600%` on a solid black backdrop), with drag-to-pan and `0` / middle-click reset.
- **View modes, transforms & animation** — cycle **80% Fit → Fullscreen → Actual Size (1:1)** via `F11` / `Alt+Enter`, toggle **Black Background** (`B`) vs. transparent Fullscreen'ish margins, rotate (`R` / `Shift+R`), flip (`H` / `V`), automatic **EXIF orientation**, background neighbor pre-decoding, and **animated GIF / WebP** playback with play/pause (`K`) and single-frame stepping (`,` / `.`).
- **Slideshow, HUD & 5-tone Vulkan toasts** — press `P` for Slideshow (configurable 2s/4s/6s/10s interval + shuffle), `Tab` to pin/unpin the status pill, auto-hiding cursor after 3 s of stillness, and animated **5-tone Vulkan toast notifications** (Info, Positive, Warning, Danger, Custom) with distinct chimes.
- **Multi-threaded 512px sRGB-mipmapped thumbnails** — single-draw-call Vulkan `SAMPLER_2D_ARRAY` grid (sized to the window, with room to preload the next screen, and edge-padded sRGB mipmaps) backed by fast + dedicated heavy-file worker lanes and disk caching under `~/.epsydo/thumbs/`, with native **WinRT PDF page-1 rendering**, in-process **`libav*` video frame thumbnails**, **2-second FFT neon audio waveform thumbnails** (up to 16 discrete channels), **folder collage thumbnails**, and **STA/SEH-isolated Windows Shell thumbnails/icons**.
- **In-process video & audio hover previews** — hover over any video tile for silent 24 fps in-process playback, or hover over any audio tile for live audio playback (`waveOut`) synced with flowing 30 fps neon FFT waveforms (up to 16 discrete channels) — powered by statically linked FFmpeg (`libav*`) with zero child processes.

### Handy File Utilities
- **Visual Similarity & lower-res cleanup** — `Tools → Find visually similar` clusters resized copies, format duplicates, and near-identical images using multi-threaded 128-bit perceptual dHash into a grouped review view with one-click Recycle Bin cleanup of lower-resolution copies. A copy is only cleaned up if it directly matches an image that is kept.
- **Exact Duplicate finder** — multi-core size-grouped SHA-256 checksum scan with batched Recycle Bin cleanup (keeping the oldest copy).
- **Favorites & batch Move** — press `Space` to favorite (`~/.epsydo/favorites.txt`), `[` / `]` to jump between favorites, and `M` to move the current folder's favorites in insertion order while preserving original timestamps.
- **Inline file actions & live Metadata viewer** — themed Vulkan modals for Rename (`F2`), Delete one or many items to the Recycle Bin (`D` / `Del`; asks before deleting for good where there is no Recycle Bin, and says when an item is a link, with a checkbox to delete its source too), and New Folder, plus a dark-mode-aware **Image Info / Metadata viewer (`I`)** displaying file details, PNG text/AI chunks (`tEXt`, `zTXt`, `iTXt`, `eXIf`), JPEG/WebP EXIF/GPS/XMP/`UserComment`, GIF comments, and BMP headers, updating live as you browse.
- **Single standalone executable** — built-in `install` and `uninstall` commands with PATH and Windows Explorer integration.

---

## Download & Install

Grab the precompiled Windows binary (`epsydo.exe`) from the [Releases](https://github.com/caseyuhrig/epsydo/releases/latest) page.

Run it directly from anywhere, or install it to `~/.epsydo/bin` with PATH and Windows Explorer integration:

```powershell
# Install to %USERPROFILE%\.epsydo\bin, add to user PATH, and register image associations
.\epsydo.exe install

# Remove PATH entry, registry associations, and the entire %USERPROFILE%\.epsydo folder
epsydo uninstall
```

> **Note:** On Windows 10/11, `install` registers `epsydo` for all supported image formats, adds **Open with epsydo** to Explorer's right-click menu, and opens Windows Default Apps directly to `epsydo` if Windows hasn't yet set it as your default image viewer. Re-running `install` from any folder safely updates or repairs an existing installation.

---

## Commands

```powershell
# Launch Explorer View at your user home folder
epsydo

# Open a folder directly in Explorer View (with or without trailing slash)
epsydo path\to\folder
epsydo path\to\folder\

# Open a single image directly in Image View
epsydo path\to\image.png

# Install / update epsydo on Windows
epsydo install

# Completely uninstall epsydo and remove %USERPROFILE%\.epsydo
epsydo uninstall
```

You can also **drag and drop** an image file or folder directly onto any `epsydo` window.

---

## Controls

### Window & Mouse

| Action | Behavior |
| --- | --- |
| **LMB Drag** (Image View, not zoomed / Explorer title bar) | Move window |
| **LMB Drag** (Image View, zoomed in) | Pan zoomed image |
| **Mouse Wheel** (Image View) | Scale floating window up to monitor bounds, then zoom image toward cursor (`100%`–`1600%`, or `25%`–`1600%` on Black Background) |
| **Middle-Click** (Image View) | Reset zoom, pan & fitted window size |
| **Drag window edges or corners** | Resize window |
| **Right-Click** | Open context menu |
| **LMB Drag Tab** (Explorer View) | Reorder tabs, tear off into a new window, or dock into another Explorer window's tab bar |
| **Middle-Click** (Explorer View) | Close tab, or open breadcrumb / sidebar / folder tile in a new tab |
| **Mouse Wheel** (Explorer View) | Scroll thumbnail grid or navigation sidebar |
| **Ctrl + Mouse Wheel** (Explorer View) | Resize thumbnail tiles (`96px`–`512px`) |
| **Hover video / audio tile** (Explorer View) | Play silent video preview / audio-synced neon FFT waveform preview |
| **Ctrl + Click** / **Shift + Click** (Explorer View) | Add or remove one item / select everything from the last clicked item to this one (`Ctrl + Shift + Click` adds the range). Click empty space to deselect |
| **Single-Click / Double-Click** (Explorer View) | Select item / Open image (in new Image View window) or subfolder |
| **Mouse Back / Forward Buttons** | Navigate folder history Back / Forward (Explorer) or Parent Folder (Image View) |

### Keyboard

| Key | Image View | Explorer View |
| --- | --- | --- |
| `Right` / `Left` | Next / previous image in folder | Move selection right / left |
| `Up` / `Down` | — | Move selection up / down a row |
| `PgUp` / `PgDn`, `Home` / `End` | — | Jump a page / jump to first or last item |
| `Shift` + any of the keys above | — | Extend the selection |
| `Ctrl+A` | — | Select everything |
| `+` / `-` | Scale window / zoom in & out | Increase / decrease thumbnail size (`96px`–`512px`) |
| `0` / `Ctrl+0` | Reset zoom & pan | — |
| `R` / `Shift+R` | Rotate 90° CW / CCW | — |
| `H` / `V` | Flip horizontal / vertical | — |
| `K` | Play / pause animated GIF or WebP | — |
| `,` / `.` | Step animation backward / forward 1 frame | — |
| `P` | Toggle Slideshow mode | Start Slideshow |
| `Tab` | Pin / unpin status overlay HUD | Pin / unpin status overlay HUD |
| `Ctrl+C` / `Ctrl+Shift+C` | Copy image pixels / full file path | Copy selected image (or folder name) / full path |
| `F2` | Rename current image | Rename selected file or folder |
| `I` | Toggle Image Info / Metadata window | Toggle Image Info / Metadata window |
| `D` / `Del` | Delete image to Windows Recycle Bin | Delete all selected items to Recycle Bin |
| `T` | Switch to Explorer View | Open selected image in Image View |
| `G` | — | Toggle Uniform Grid / Justified Gallery layout |
| `C` | — | Toggle filename captions |
| `N` / `F9` | — | Toggle Minimal mode (hide / show Explorer chrome) |
| `F` | — | Toggle **Favorites Only** filter |
| `Ctrl+F` / `/` | — | Focus live search box |
| `S` | Cycle sort order (`Last Modified` / `Name`) | Cycle sort order (`Last Modified` / `Name`) |
| `Space` | Toggle favorite (`~/.epsydo/favorites.txt`) | Toggle favorite on selected item |
| `[` / `]` | Previous / next favorite in current folder | Jump selection to previous / next favorite |
| `M` | Move folder's favorites to a chosen folder | Move folder's favorites to a chosen folder |
| `Ctrl+T` / `Ctrl+W` | — | Open new tab / close active tab |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | — | Switch to next / previous tab |
| `Alt+Left` / `Alt+Right` | — | Navigate folder history Back / Forward |
| `Backspace` / `Alt+Up` | Go up one folder | Go up one folder |
| `F5` | — | Refresh current folder |
| `Enter` | — | Open selected image or subfolder |
| `Alt+Enter` / `F11` | Cycle size: 80% fit → Fullscreen → Actual Size | Open selected image in Fullscreen |
| `B` | Toggle solid black / transparent background | — |
| `Esc` | Close Info / stop slideshow / close window | Close dropdown / drop back to one selected item / clear filters / return or quit |
| `Alt+F4` | Quit | Quit |

### Explorer Command Bar & Context Menu

- **Explorer Command Bar:** `New` (create subfolder), `Rename`, `Delete`, **Sort** (`Last modified` / `Name`), **View** (`Uniform grid` / `Justified gallery`, tile size presets, `Filenames`, `Favorites only`, `Minimal mode`), **Filter** (media type, orientation, dominant-color swatches, clear all), **Tools** (`Find visually similar...`, `Recycle lower-res copies...`, `Find exact duplicates...`, `Move favorites...`), and `Minimal (N)`.
- **Right-Click Context Menu:** Copy Filename / Path / Image, Open Folder in Windows Explorer, Rename, Image Info, Delete, Check for Duplicates, Favorite controls (`Space`, `[`, `]`, `F`, `M`), Explorer toggles (`Thumbnails`, `Minimal Mode`, `Show Filenames`, `Parent Folder`), View Size & Reset Zoom, Transform (Rotate/Flip), Animation Play/Pause, Slideshow (2s/4s/6s/10s + Shuffle), Black Background, Status Overlay, Sort, and Quit.

---

## Supported Formats

- **Images (Image View & Explorer thumbnails):** `PNG`, `JPG` / `JPEG` / `JFIF` (with EXIF auto-orientation), `WEBP` (static & animated via `libwebp`), `GIF` (static & animated), `BMP`, `TGA`, `PSD`, `HDR`, `PIC`, `PNM`, `PGM`, `PPM`.
- **Video (Explorer in-process `libav*` thumbnails & silent hover previews):** `MP4`, `M4V`, `MOV`, `MKV`, `WEBM`, `AVI`, `WMV`, `FLV`, `MPG`, `MPEG`, `TS`, `M2TS`, `MTS`, `3GP`, `OGV`, `VOB`, `ASF`, `RMVB`, `DIVX`.
- **Audio (Explorer 2s FFT neon waveform thumbnails & audio-synced hover previews, up to 16 channels):** `MP3`, `WAV`, `FLAC`, `OGG`, `OPUS`, `M4A`, `AAC`, `WMA`, `AIFF`, `AIF`, `ALAC`, `APE`, `WV`, `MKA`, `AMR`.
- **Documents & Other Files:** `PDF` (native WinRT `Windows.Data.Pdf` page-1 rendering) plus all other file types via STA/SEH-isolated Windows Shell thumbnails and icons.

---

## Architecture & Building from Source

`epsydo` is a native C++20 desktop application sharing a single Vulkan Filament engine across multiple borderless Explorer and Image View windows, with modular platform bindings (`src/platform/win32_*.cpp`), a multi-lane thumbnail pipeline (`src/thumb_cache.cpp`, `src/thumb_generator.cpp`), static in-process FFmpeg decoding (`src/media_decode.cpp`), and a shared glowing FFT waveform renderer (`src/audio_waveform.cpp`).

### Prerequisites (Windows x64)

- **Visual Studio** (2022 or newer with *Desktop development with C++*)
- **CMake 3.24+**
- **[vcpkg](https://github.com/microsoft/vcpkg)** with the `VCPKG_ROOT` environment variable set to your vcpkg directory. All manifest dependencies in `vcpkg.json` are installed automatically on configure:
  - `glfw3`, `stb`, `libwebp`, `vulkan-headers`
  - `freetype`, `harfbuzz`, `icu`, `ms-gsl`, `boost-container-hash` (for Cobbletext text shaping)
  - `ffmpeg` (`avcodec`, `avformat`, `swscale`, `swresample`, `dav1d`, `zlib`)

**Automatically fetched by CMake (`FetchContent`):**
- **Google Filament (`v1.81.1`)** — downloaded on first configure (or set `FILAMENT_ROOT` to reuse an existing Filament Windows SDK).
- **Cobbletext** — fetched and compiled statically for FreeType + HarfBuzz + ICU text layout and glyph atlas rendering.

### Build on Windows (PowerShell / cmd)

```powershell
cmake --preset windows-x64
cmake --build --preset release
```

The compiled executable is written to `build\Release\epsydo.exe`.

### Build from WSL2

```bash
./build.sh
```

`build.sh` stages the source to `%LOCALAPPDATA%\epsydo-build`, reads `VCPKG_ROOT` from your WSL2 or Windows environment, builds with Windows `cmake.exe`, and copies `epsydo.exe` to the repository root.

`./build.sh --test` builds and runs the data-safety tests (selecting, deleting, links, favorites, settings, PATH and similar-image cleanup). They use a temporary profile, but each run leaves a few tiny `epsydo-test-*` items in your Recycle Bin.

### Git hooks

Run this once in each new clone. The hook removes `Co-authored-by` lines from commit messages.

```bash
git config core.hooksPath scripts/git-hooks
```
