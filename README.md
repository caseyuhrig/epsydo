<p align="center">
  <img src="assets/epsydo.png" alt="epsydo icon" width="128" height="128" />
</p>

<h1 align="center">epsydo</h1>

<p align="center">
  A fast, minimal, borderless C++20 Vulkan image viewer for Windows built on <a href="https://github.com/google/filament">Google Filament</a> and <a href="https://www.glfw.org/">GLFW</a>.
</p>

---

## Features

- **Hardware-accelerated Vulkan rendering** via Filament with mipmaps and accurate linear-to-sRGB output (no tone-mapping distortion).
- **Borderless, flicker-free window** — opens images fitted to **80% of the monitor** (maintaining aspect ratio, centered) and cycles cleanly between **80% fit → Fullscreen → Actual Size (1:1)** via `F11` / `Alt+Enter`. Double-buffered window swaps and DWM VBlank sync eliminate resize stretch and taskbar button flicker.
- **Instant folder browsing & live watching** — indexes folders asynchronously on a background thread using portable C++20 STL, monitors the open folder in real time (`ReadDirectoryChangesW`) to automatically pick up copied-in, renamed, or deleted images, sorts by **Last Modified** (newest first, default) or **Name** (natural sort), and pre-decodes adjacent images in the background.
- **Fullscreen'ish mode** — monitor-sized borderless window with transparent margins outside the image's aspect ratio (never triggers OS-level exclusive fullscreen).
- **Zoom, Pan, Rotate & Flip** — mouse-wheel zoom toward the cursor (`25%`–`1600%`), drag to pan when zoomed in, `0` / middle-click to reset, plus non-destructive rotate (`R` / `Shift+R`) and flip (`H` / `V`), and automatic **EXIF orientation** on JPEG photos.
- **WebP & Animated GIF / WebP Playback** — native `libwebp` static & animated WebP decoding and smooth animated GIF playback with play/pause (`K`) and single-frame stepping (`,` / `.`).
- **Multi-threaded Thumbnail View & Folder Browsing** — single-draw-call Vulkan `SAMPLER_2D_ARRAY` grid (1,024 GPU slots with full-page+ lookahead) showing subfolders and images, live thumbnail resizing (`Ctrl+Wheel` / `+` `-`), **Favorites-Only** filtering (`F`), `Backspace` / mouse Back button / `Alt+Up` to go up a folder, and a multi-threaded SIMD (`stb_image_resize2`) disk cache stored under `~/.epsydo/thumbs/<path>/<filename>.thumb.png`.
- **Favorites, Batch Move & Fast Duplicate Cleanup** — press `Space` to flag favorites (`~/.epsydo/favorites.txt`), `[` / `]` to jump between favorites, `M` to move the current folder's favorites in order while preserving timestamps, and **Check for Duplicates** (multi-core SHA-256 + batched single-transaction Recycle Bin deletion, keeping the oldest copy).
- **Slideshow, Persistent Settings & Status Overlay** — press `P` for Slideshow mode (configurable interval + shuffle), `Tab` to pin/unpin the minimal status pill (with automatic 1.5 s action toasts), `F2` to rename files inline, `Ctrl+C` / `Ctrl+Shift+C` to copy image/path, and automatic preference persistence in `~/.epsydo/settings.ini`.
- **Image metadata viewer (`I`)** — opens a 1024×768 word-wrapped dark-mode-aware system window displaying file details, PNG text/AI chunks (`tEXt`, `zTXt`, `iTXt`, `eXIf`), JPEG/WebP EXIF/GPS/XMP/`UserComment`, GIF comments, and BMP headers, updating live as you browse.
- **Auto-hiding cursor** — automatically hides the mouse pointer after 3 seconds of stillness over the image and restores it immediately on movement.
- **Single standalone executable** — includes built-in `install` and `uninstall` commands with no external installer required.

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
# Open a single image
epsydo path\to\image.png

# Open a folder directly in Thumbnail View (with or without trailing slash)
epsydo path\to\folder
epsydo path\to\folder\

# Install / update epsydo on Windows
epsydo install

# Completely uninstall epsydo and remove %USERPROFILE%\.epsydo
epsydo uninstall
```

You can also **drag and drop** an image file or folder directly onto the window.

---

## Controls

### Window & Mouse

| Action | Behavior |
| --- | --- |
| **LMB Drag** (Image View, not zoomed / Thumbnail background) | Move window |
| **LMB Drag** (Image View, zoomed in) | Pan zoomed image |
| **Mouse Wheel** (Image View) | Zoom in / out toward cursor (`25%`–`1600%`) |
| **Middle-Click** (Image View) | Reset zoom & pan |
| **Drag window edges or corners** | Resize window |
| **Right-Click** | Open context menu |
| **Mouse Wheel** (Thumbnail View) | Scroll thumbnail grid |
| **Ctrl + Mouse Wheel** (Thumbnail View) | Resize thumbnail tiles (`96px`–`384px`) |
| **Single-Click** (Thumbnail View) | Select thumbnail |
| **Double-Click** (Thumbnail View) | Open selected image or subfolder |
| **Mouse Back Button** | Go up one folder |

### Keyboard

| Key | Image View | Thumbnail View |
| --- | --- | --- |
| `Right` / `Left` | Next / previous image in folder | Move selection right / left |
| `Up` / `Down` | — | Move selection up / down a row |
| `PgUp` / `PgDn` | — | Jump up / down a page |
| `Home` / `End` | — | Jump to first / last thumbnail |
| `+` / `-` | Zoom in / out | Increase / decrease thumbnail size |
| `0` | Reset zoom & pan | — |
| `R` / `Shift+R` | Rotate 90° CW / CCW | — |
| `H` / `V` | Flip horizontal / vertical | — |
| `K` | Play / pause animated GIF or WebP | — |
| `,` / `.` | Step animation backward / forward 1 frame | — |
| `P` | Toggle Slideshow mode | Start Slideshow |
| `Tab` | Pin / unpin status overlay HUD | Pin / unpin status overlay HUD |
| `Ctrl+C` | Copy image pixels to clipboard | Copy selected image (or folder name) |
| `Ctrl+Shift+C` | Copy full file path to clipboard | Copy selected item's full path |
| `F2` | Rename current image | Rename selected image |
| `I` | Toggle Image Info / Metadata window | Toggle Image Info / Metadata window |
| `D` | Delete image to Windows Recycle Bin | Delete selected image to Recycle Bin |
| `T` | Switch to Thumbnail View | Open selected image in Image View |
| `F` | — | Toggle **Favorites Only** filter |
| `S` | Cycle sort order (`Last Modified` / `Name`) | Cycle sort order (`Last Modified` / `Name`) |
| `Space` | Toggle favorite (star indicator, `~/.epsydo/favorites.txt`) | Toggle favorite on selected thumbnail |
| `[` / `]` | Previous / next favorite in current folder | Jump selection to previous / next favorite |
| `M` | Move favorites to a chosen folder | Move favorites to a chosen folder |
| `Enter` | — | Open selected image or subfolder |
| `Backspace` / `Alt+Up` | Go up one folder | Go up one folder (selects previous subfolder) |
| `Alt+Enter` / `F11` | Cycle size: 80% fit → Fullscreen → Actual Size | Open selected image in Fullscreen |
| `B` | Toggle solid black / transparent background | — |
| `Esc` | Stop slideshow / reset zoom / exit fullscreen | Return to Image View |
| `Q` / `Alt+F4` | Quit | Quit |

### Right-Click Context Menu

1. **Copy Filename** — copies the image filename to the clipboard.
2. **Copy Path** — copies the full resolved file path to the clipboard.
3. **Copy Image** — copies the image pixels to the clipboard (`CF_DIB`).
4. **Open Folder** — opens Windows Explorer with the image selected.
5. **Image Info** (`I`) — toggles a resizable system window with copyable file and embedded metadata (EXIF, XMP, PNG text chunks).
6. **Delete** (`D`) — moves the active/selected image to the Windows Recycle Bin.
7. **Check for Duplicates** — checksums images in the current folder (size-grouped SHA-256), shows how many duplicates were found, and optionally sends duplicates to the Recycle Bin while keeping the oldest copy of each image.
8. **Favorite** (`Space`) — toggles favorite status for the active/selected image (persisted in `~/.epsydo/favorites.txt`).
9. **Previous Favorite** (`[`) / **Next Favorite** (`]`) — jump to the previous or next favorited image in the current folder.
10. **Move Favorites** (`M`) — opens the system folder picker and a progress dialog (with **Cancel** and exit protection) to move the current folder's favorited files in insertion order while preserving original timestamps, removing each entry as it moves and updating the open view live (jumping to the next non-favorite image or displaying a "No images in this folder" screen if emptied).
11. **Thumbnails** (`T`) — toggles between Image View and Thumbnail View.
12. **Parent Folder** (`Backspace`) — goes up one folder in Thumbnail View (also bound to the mouse Back button and `Alt+Up`).
13. **View Size** (`F11`) — choose or cycle between **Fit 80%** (default), **Fullscreen**, and **Actual Size**.
14. **Black Background** (`B`) — toggles a solid black vs. transparent background on the single-image screen (works across 80% fit, Fullscreen, and Actual Size, as well as transparent PNGs).
15. **Sort** (`S`) — choose **Last Modified** (default, newest first) or **Name** (natural order).
16. **Quit** (`Q`) — close `epsydo`.

---

## Supported Formats

`PNG`, `JPG` / `JPEG` (with EXIF auto-orientation), `WEBP` (static & animated via `libwebp`), `GIF` (static & animated), `BMP`, `TGA`, `PSD`, `HDR`, `PIC`, `PNM`, `PGM`, `PPM`.

---

## Building from Source

### Prerequisites (Windows x64)

- **Visual Studio** (2022 or newer with Desktop development with C++)
- **CMake 3.24+**
- **[vcpkg](https://github.com/microsoft/vcpkg)** with the `VCPKG_ROOT` environment variable set to your vcpkg directory (`glfw3`, `stb`, and `libwebp` are installed automatically via `vcpkg.json`)

Google Filament (`v1.81.1`) is downloaded automatically by CMake via `FetchContent` on the first configure (or set `FILAMENT_ROOT` to reuse an existing Filament Windows SDK).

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
