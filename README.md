<p align="center">
  <img src="assets/epsydo.png" alt="epsydo icon" width="128" height="128" />
</p>

<h1 align="center">epsydo</h1>

<p align="center">
  <strong>A fast file explorer, media viewer, and photo utility — shipped as a single standalone x64 executable.</strong>
</p>

---

## What It Does

- **Fast multi-tab file explorer** — Drag tabs to reorder, tear them off into new windows, or dock them back together. Browse with a collapsible sidebar, clickable breadcrumbs, live search (`Ctrl+F`), and automatic light/dark theme matching.
- **Smooth thumbnail browsing & hover previews** — Switch between Uniform Grid and Justified Gallery (`G`), resize tiles on the fly (`Ctrl+Wheel`), and hover over videos or audio files for instant previews (with live waveforms for audio).
- **Lightweight borderless image viewer** — Open images in clean, independent windows with smooth wheel-to-scale and pixel zoom, animated GIF/WebP playback, rotation/flipping, slideshows (`P`), and a live metadata inspector (`I`).
- **Filtering & sorting** — Filter folders by file type, orientation, dominant color, or favorites (`F`), and sort by last modified or name (`S`). Settings are remembered per folder.
- **Built-in file cleanup tools** — Find exact duplicates, cluster visually similar images to clean up lower-resolution copies, star favorites (`Space`) and batch-move them (`M`), and multi-select files for safe Recycle Bin deletion.

---

## Download & Install

Grab the precompiled x64 binary (`epsydo.exe`) from the [Releases](https://github.com/caseyuhrig/epsydo/releases/latest) page.

Run it directly from anywhere, or install it to `~/.epsydo/bin` with PATH and right-click menu integration:

```powershell
# Install and register file associations
.\epsydo.exe install

# Remove PATH entry, file associations, and ~/.epsydo
epsydo uninstall
```

---

## Usage

```powershell
epsydo                  # Open Explorer at your home folder
epsydo path\to\folder   # Open a folder in Explorer
epsydo path\to\image.png # Open an image directly
```

You can also **drag and drop** any image or folder onto an `epsydo` window.

---

## Key Shortcuts

| Key | Action |
| --- | --- |
| `Left` / `Right` / `Up` / `Down` | Browse images or move selection (`Shift` to multi-select) |
| `Mouse Wheel` / `+` / `-` | Scale window & zoom (Image View) · `Ctrl+Wheel` resizes tiles (Explorer) |
| `F11` / `Alt+Enter` | Cycle Fit → Fullscreen → Actual Size (1:1) |
| `G` / `C` / `N` | Toggle Gallery layout / filename captions / Minimal mode |
| `Ctrl+F` / `/` | Search files in the current folder |
| `Ctrl+T` / `Ctrl+W` | New tab / close tab |
| `Space` / `F` / `M` | Favorite item / filter Favorites Only / move folder favorites |
| `F2` / `Del` / `I` | Rename / delete to Recycle Bin / Image Info & metadata |
| `R` / `H` / `V` / `B` | Rotate / flip horizontal / flip vertical / toggle black background |
| `P` / `K` | Start slideshow / play or pause GIF & WebP animation |
| `T` / `Esc` | Switch between Image View & Explorer / close or clear |

<details>
<summary>Full mouse &amp; keyboard reference</summary>

### Mouse
- **Image View:** Drag to move window (or pan when zoomed), middle-click to reset zoom/size, right-click for menu, mouse Back/Forward to go to parent folder.
- **Explorer:** Drag tabs to reorder, tear off, or dock; middle-click tabs to close or folders/breadcrumbs to open in a new tab; `Ctrl+Click` / `Shift+Click` to multi-select; click empty space to deselect; hover video or audio tiles to preview.

### Additional Shortcuts
- `Ctrl+A`: Select all · `PgUp`/`PgDn`/`Home`/`End`: Jump in grid (`Shift` extends selection)
- `0` / `Ctrl+0`: Reset zoom & pan · `Shift+R`: Rotate 90° CCW
- `,` / `.`: Step animation backward / forward 1 frame
- `Tab`: Pin / unpin status overlay · `S`: Cycle sort (`Last Modified` / `Name`)
- `[` / `]`: Jump to previous / next favorite · `Ctrl+C` / `Ctrl+Shift+C`: Copy image / full path
- `Ctrl+Tab` / `Ctrl+Shift+Tab`: Switch tabs · `Alt+Left` / `Alt+Right`: Back / Forward
- `Backspace` / `Alt+Up`: Parent folder · `F5`: Refresh · `Alt+F4`: Quit

</details>

---

## Supported Formats

- **Images:** PNG, JPG/JPEG/JFIF, WEBP (static & animated), GIF (static & animated), BMP, TGA, PSD, HDR, PIC, PNM/PGM/PPM
- **Video (thumbnails & hover previews):** MP4, M4V, MOV, MKV, WEBM, AVI, WMV, FLV, MPG/MPEG, TS/M2TS/MTS, 3GP, OGV, VOB, ASF, RMVB, DIVX
- **Audio (waveform thumbnails & hover previews):** MP3, WAV, FLAC, OGG, OPUS, M4A, AAC, WMA, AIFF/AIF, ALAC, APE, WV, MKA, AMR
- **Documents & Other Files:** PDF (page-1 thumbnails) plus system thumbnails and icons for other file types

---

## Building from Source

Requires Visual Studio (2022+, C++ desktop workload), CMake 3.24+, and [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```powershell
# PowerShell / cmd
cmake --preset windows-x64
cmake --build --preset release
```

```bash
# WSL2
./build.sh          # Build x64 binary (epsydo.exe)
./build.sh --test   # Run data-safety tests
```

---

## Technical Documentation

For rendering details, thumbnail/media pipelines, algorithms, dependencies, and source layout, see [docs/architecture.md](docs/architecture.md) (and [docs/design/dialogs.md](docs/design/dialogs.md) / [docs/themes/fluent.md](docs/themes/fluent.md) for UI design and theme specs).
