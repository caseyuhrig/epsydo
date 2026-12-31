# `epsydo` Unified Vulkan UI Architecture (`src/ui/`)

This document inventories every surface that currently draws UI or graphics in `epsydo` and defines a unified, object-oriented Vulkan UI layer built around `UiComponent` → `UiContainer` → `UiFrame` → `UiWindow` / `UiDialog` / `UiModalDialog` and reusable leaf controls (`UiTextControl` → `UiTextInput` / `UiTextArea`, `UiButton`, `UiScrollbar`, `UiProgressBar`, etc.).

---

## 1. Current Graphics & UI Inventory

Today, graphics and UI rendering are split across **5 separate mechanisms**:

| Surface | Current Implementation | Target in Unified UI Layer |
| --- | --- | --- |
| **Explorer Chrome** (tabs, caption buttons, address/breadcrumbs, search box, command bar, nav tree, splitter, scrollbars, captions, status bar) | Immediate-mode structs + free functions in `src/explorer_ui.{hpp,cpp}` (`ui.mat`) | App-level `ExplorerWindow : UiWindow` (`src/explorer_window.{hpp,cpp}`) composing generic `src/ui/` controls (`UiTextInput`, `UiButton`, `UiScrollbar`, `UiSplitter`, `UiPopupMenu`) |
| **Toolbar Dropdown Menus** (Sort, View, Filter + 9 color swatches, Tools) | Inline inside `src/explorer_ui.cpp` (`ui.mat`) | Generic `UiPopupMenu` (`UiFrame`) in `src/ui/` |
| **Modal Dialogs** (Rename, Delete, Confirm, Duplicate/Similarity prompts) | `ModalDialogState` + free functions in `src/modal_dialog.{hpp,cpp}` (`ui.mat`) | Generic `UiModalDialog` (`UiDialog` → `UiFrame`) in `src/ui/` composing `UiLabel`, `UiTextInput`, `UiButton` |
| **Toast Notifications** (5 tones + rise/fade animation) | `ToastNotification` + free functions in `src/toast_overlay.{hpp,cpp}` (`ui.mat`) | Generic `UiToast` (`UiFrame`) in `src/ui/` composing `UiLabel` + close `UiButton` |
| **HUD Status Pill** (`Tab` / temporary action pills) | CPU GDI text rasterizer (`platform::drawCenteredTextOnRgba`) uploaded to `hudTexture` + separate `materials/hud.mat` + `hudMesh` | Generic `UiHudPill` (`UiFrame`) in `src/ui/` rendered directly via Cobbletext + `ui.mat` (**removes `hud.mat`, `hudTexture`, `hudMesh`, and GDI text rendering**) |
| **Empty Folder Card** (`"No images in this folder"`) | CPU GDI text rasterizer (`renderEmptyFolderCardRgba` in `app_types.hpp`) uploaded as fake `imageTexture` | Generic `UiEmptyCard` (`UiFrame`) in `src/ui/` rendered directly via Cobbletext + `ui.mat` (**removes `renderEmptyFolderCardRgba` and `drawCenteredTextOnRgba`**) |
| **Image Info / Metadata Viewer (`I`)** | Native Win32 `NativeMetadataWindow` (`EDIT` control in `src/platform/win32_dialogs.cpp`) | App-level standalone Vulkan window `MetadataWindow : UiWindow` (`src/metadata_window.{hpp,cpp}`) composing `UiWindow` + `Copy All` `UiButton` + read-only monospace `UiTextArea` (**removes `NativeMetadataWindow`**) |
| **Batch Progress Dialog** (Move Favorites, Duplicate/Similarity scan) | Native Win32 `NativeProgressDialog` (`msctls_progress32` in `src/platform/win32_dialogs.cpp`) | Generic `UiProgressDialog` (`UiModalDialog`) in `src/ui/` hosting `UiLabel`, `UiProgressBar`, and `Cancel` `UiButton` (**removes `NativeProgressDialog` & `Win32WindowBase`**) |
| **Image Quad, Thumbnail Grid, Favorite Stars** | Dedicated GPU media shaders: `materials/image.mat`, `materials/thumb_grid.mat`, `materials/star.mat` | **Keep as dedicated GPU media layers** (wrapped cleanly by `UiImageCanvas` / `UiThumbGridViewport` layout bounds inside `UiWindow`, without routing 512-layer textures or video frames through `ui.mat`) |
| **OS Folder Picker & Right-Click Context Menu** | Native Win32 `IFileOpenDialog` (`pickFolderDialog`) & `TrackPopupMenuEx` (`showContextMenu`) | Keep `IFileOpenDialog` native (standard OS folder chooser). Context menu can stay native initially or optionally move to `UiPopupMenu` later. |

---

## 2. Class Hierarchy (Reusable Toolkit `src/ui/` vs. App Layer `src/`)

**Boundary rule:** `src/ui/` is a **pure, generic Vulkan UI toolkit** — it has zero knowledge of `epsydo` domain concepts (`FolderIndex`, `Metadata`, `Favorites`, `Settings`, or `<GLFW/glfw3.h>`). App-specific windows live outside `src/ui/` and extend/compose the toolkit.

All Vulkan UI elements share a single lightweight base class (`UiComponent`) and render into the **same single-draw-call `ui.mat` vertex/index buffer** (`UiMeshBuilder`) — preserving 60+ fps and zero draw-call bloat while giving every element consistent geometry, clipping, theme, focus, hit-testing, and event routing.

```text
--- Generic UI Toolkit (src/ui/) ---

UiComponent  (abstract base)
├── UiContainer : UiComponent
│   └── UiFrame : UiContainer
│       ├── UiWindow : UiFrame                   (generic top-level Vulkan window root + hover/focus/capture router)
│       ├── UiDialog : UiFrame                   (generic floating card: header bar, close button, body, footer)
│       │   ├── UiModalDialog : UiDialog         (scrim + tone banner + Confirm/Cancel + optional UiTextInput)
│       │   └── UiProgressDialog : UiModalDialog (live status label + UiProgressBar + Cancel button)
│       ├── UiPopupMenu : UiFrame                (generic dropdown/context menu: items, shortcuts, radio/check, swatches)
│       ├── UiToast : UiFrame                    (generic animated 5-tone toast card with dismiss X)
│       ├── UiHudPill : UiFrame                  (generic floating status pill)
│       └── UiEmptyCard : UiFrame                (generic centered empty-state message card)
│
└── Leaf Controls (: UiComponent)
    ├── UiLabel : UiComponent                    (single-line elided or multi-line wrapped Cobbletext text)
    ├── UiButton : UiComponent                   (Default / Accent / Danger / Ghost / Caption / Icon styles)
    ├── UiScrollbar : UiComponent                (vertical & horizontal Win11 slim scrollbar)
    ├── UiSplitter : UiComponent                 (draggable vertical/horizontal pane divider)
    ├── UiProgressBar : UiComponent              (smooth determinate/indeterminate progress bar)
    └── UiTextControl : UiComponent              (abstract base: UTF-8/word stepping, selection, clipboard,
        │                                         readOnly, blink timer, unified key/char & caret/selection draw)
        ├── UiTextInput : UiTextControl          (single-line: Modal Rename, Search)
        └── UiTextArea : UiTextControl           (multi-line: line buffer, viewport culling, undo/redo,
                                                  vertical + horizontal UiScrollbar, optional mono/wrap/gutter)

--- Application Windows (src/, composing src/ui/) ---

├── MetadataWindow : UiWindow      (src/metadata_window.{hpp,cpp} — standalone Vulkan window: titlebar, Copy All, UiTextArea)
├── ExplorerWindow : UiWindow      (src/explorer_window.{hpp,cpp} — Explorer chrome: tabs, address/search, command bar, nav tree, status bar)
└── ImageOverlayWindow : UiWindow  (Image View overlay root: UiHudPill, UiEmptyCard, UiToast, UiModalDialog)
```

---

## 3. Core Design & Contracts

### A. Platform-Agnostic Events & Capture/Focus Routing (`src/ui/ui_events.hpp`, `src/ui/ui_glfw_adapter.hpp`)
- **Zero `<GLFW/glfw3.h>` inside `src/ui/`**:
  - `UiKey` (`Left`, `Right`, `Up`, `Down`, `Home`, `End`, `PageUp`, `PageDown`, `Enter`, `Escape`, `Backspace`, `Delete`, `Tab`, `A`, `C`, `V`, `X`, `Y`, `Z`, etc.), `UiKeyAction` (`Press`, `Repeat`, `Release`), `UiMouseButton` (`Left`, `Right`, `Middle`, `Back`, `Forward`), `UiMods` (`shift`, `ctrl`, `alt`, `super`).
  - `UiKeyEvent`, `UiMouseEvent` (including `clickCount` for double/triple-click word/line selection), `UiScrollEvent`, and `UiClipboard` (`getText` / `setText` callbacks).
  - One tiny adapter (`src/ui/ui_glfw_adapter.hpp`) converts GLFW callbacks into `Ui*Event` structs at the window boundary.
- **Centralized routing on `UiWindow`**:
  - Tracks `hoveredComponent_`, `capturedComponent_` (active mouse drag capture), and `focusedComponent_` (keyboard target).
  - `dispatchMouseMove` updates hover transitions and forwards drags to `capturedComponent_` even outside its bounds.
  - `dispatchMouseButton` sets/releases capture, updates `focusedComponent_`, and bubbles unhandled events upward.
  - `dispatchMouseScroll` hits the deepest component under the cursor and bubbles upward if unhandled.
  - `dispatchKey` / `dispatchChar` sends input to `focusedComponent_` first (bubbling upward), letting app-level hotkeys run only when the UI didn't consume the event.
  - Eliminates manual per-widget drag/focus flags (`searchDragSelecting`, `navScrollbarDragging`, `gridScrollbarDragging`, `modalState.draggingSelection`).

### B. `UiComponent` (`src/ui/ui_component.hpp`)
- **State**:
  - `UiRect bounds` (client pixels)
  - `bool visible = true`, `bool enabled = true`, `bool clipToBounds = false`
  - `bool hovered = false`, `bool pressed = false`
  - `bool focusable = false`, `bool focused = false`, `bool focusVisible = false` (keyboard focus ring shown only on Tab navigation, not mouse click), `int tabOrder = 0`
  - `std::string tooltip` (reserved hook for future hover tooltips)
  - `UiComponent* parent = nullptr`
- **Virtual lifecycle, rendering & input interface**:
  - `virtual void layout(const UiRect& available, UiLayoutCtx& ctx)`
  - `virtual UiComponent* hitTest(float x, float y)` (returns deepest visible/enabled child containing `(x, y)`)
  - `virtual void render(UiRenderCtx& ctx) const = 0`
  - `virtual bool onMouseButton(const UiMouseEvent& e)`
  - `virtual bool onMouseMove(const UiMouseEvent& e)`
  - `virtual bool onMouseScroll(const UiScrollEvent& e)`
  - `virtual bool onKey(const UiKeyEvent& e)`
  - `virtual bool onChar(const std::string& utf8)`
  - `virtual void onFocusChanged(bool nowFocused)`
- **Cross-cutting toolkit hooks (lightweight, zero bloat)**:
  - **Dirty & animation bubbling**: `void markDirty()` walks `parent_` up to `UiWindow`; `virtual bool isAnimating() const` reports live caret blink / toast fade / progress motion so the event loop sleeps at 0% CPU when idle.
  - **Cursor shape (`UiCursor`)**: `enum class UiCursor { Default, IBeam, Hand, ResizeH, ResizeV };` + `virtual UiCursor cursor() const` (`UiTextControl` → `IBeam`, `UiSplitter` → `ResizeH`/`ResizeV`, clickable `UiButton` → `Hand` or `Default`). `UiWindow` queries the hovered/captured component automatically.
  - **Accessibility metadata (`UiA11yInfo`)**: `enum class UiA11yRole { None, Window, Dialog, Button, TextInput, TextArea, Label, Scrollbar, ProgressBar, Menu, MenuItem, Tab, TreeItem };` + `virtual UiA11yInfo accessibleInfo() const` (role, accessible name, current value, checked/expanded state). Populated naturally by each control with near-zero cost.
- **Context structs** (passed down during layout/render, zero global singletons):
  - `UiLayoutCtx { int fbWidth; int fbHeight; float dpi; const UiTheme& theme; UiFontAtlas& font; }`
  - `UiRenderCtx { UiMeshBuilder& mb; UiFontAtlas& font; const UiTheme& theme; float dpi; UiRect clip; }`

### C. Focus Management & Overlay Z-Order Stack (`src/ui/ui_focus.hpp`, `src/ui/ui_window.hpp`)
- **`UiFocusManager`** (owned by `UiWindow`):
  - `setFocus(UiComponent* c, bool keyboardDriven)` / `clearFocus()`
  - `moveFocusNext()` / `moveFocusPrev()` (`Tab` / `Shift+Tab` in `tabOrder` across focusable visible/enabled controls)
  - **Focus scopes**: `pushFocusScope(UiContainer* scope)` / `popFocusScope()` — opening a `UiModalDialog` automatically traps `Tab` inside the dialog and restores the previously focused control when the modal closes.
- **Explicit Z-Order Overlay Stack on `UiWindow`**:
  - Paint order: `Content → Chrome → Popups (UiPopupMenu) → Toasts (UiToast) → Modals (UiModalDialog / UiProgressDialog)` (and future `Tooltips` on top).
  - Hit-test order: exact reverse (`Modals → Toasts → Popups → Chrome → Content`) so overlays are never clipped by parent containers and always receive events first.

### D. `UiContainer` & `UiFrame` (`src/ui/ui_frame.hpp`)
- **`UiContainer`**:
  - Holds non-owning or owning child pointers (`std::vector<UiComponent*>` for composed member children — zero unnecessary heap allocations when a dialog owns `UiButton confirmBtn_` as a direct member!).
  - Default `hitTest()` walks children in reverse paint order (topmost overlay wins!).
  - Default `render()` paints children in forward order, intersecting `ctx.clip` when `clipToBounds` is true.
- **`UiFrame`**:
  - Adds common surface styling: `backgroundColor`, `borderColor`, `borderWidthDip`, `cornerRadiusDip`, `shadowBlurDip`, `shadowOffsetYDip`, `shadowColor`, `paddingDip`, and `opacity` (used by `UiToast` fade animations and dialogs!).
  - Renders shadow → background rounded rect → children → crisp border stroke in one reusable `render()` implementation.

### E. `UiWindow`, `UiDialog`, `UiModalDialog`, `UiProgressDialog` & App Windows
- **`UiWindow : public UiFrame`** (`src/ui/ui_window.{hpp,cpp}`):
  - Generic top-level Vulkan UI surface root with hover/focus/drag-capture event routing, optional standard Win11 titlebar + min/max/close `UiButton`s, and resize-edge hit-testing.
- **`UiDialog : public UiFrame`** (`src/ui/ui_dialog.{hpp,cpp}`):
  - Generic floating card with `headerRect`, `bodyRect`, and optional `footerRect` with right-aligned action `UiButton`s, auto-sized and clamped cleanly inside the viewport.
- **`UiModalDialog : public UiDialog`**:
  - Generic system alert/confirm/prompt dialog: translucent scrim, left slanted tone accent banner (`ModalTone`), wrapped `UiLabel` message, optional `UiTextInput`, inline `errorText` `UiLabel`, and `Cancel` / `Confirm` `UiButton`s.
- **`UiProgressDialog : public UiModalDialog`**:
  - Generic progress modal: live `UiProgressBar` + status `UiLabel` + `Cancel` `UiButton` rendered directly in Vulkan while background tasks run.
- **App-level `MetadataWindow : public UiWindow`** (`src/metadata_window.{hpp,cpp}`):
  - Lives in the app layer (outside `src/ui/`), opens as a **separate standalone normal Vulkan window** sharing `SharedRuntime`'s Vulkan engine, composing `UiWindow`'s titlebar + `Copy All` `UiButton` + a full-height read-only monospace `UiTextArea`, live-updating as you browse images.

### F. `UiTextControl`, `UiTextInput`, and `UiTextArea` (`src/ui/ui_text_control.{hpp,cpp}`, `ui_text_input.{hpp,cpp}`, `ui_text_area.{hpp,cpp}`)
- **`UiTextControl : public UiComponent`** (shared base — zero duplication):
  - UTF-8 char & word stepping (`prevUtf8Char`, `nextUtf8Char`, `prevUtf8Word`, `nextUtf8Word`).
  - Common state: `bool readOnly`, `bool dragSelecting`, `caretBlinkEpoch`, `UiFontSize fontSize`.
  - Unified `onKey()` / `onChar()` router handling `Ctrl+A/C/X/V/Z/Y`, `Backspace`/`Delete`, `Left`/`Right`/`Home`/`End` (+ `Shift` select, `Ctrl` word jump), honoring `readOnly` and `allowNewlines()`.
  - Shared helpers for drawing selection highlight rects and the blinking caret via `UiMeshBuilder`.
- **`UiTextInput : public UiTextControl`**:
  - Single-line `std::string text`, `caretByte`, `selAnchorByte`, horizontal `scrollX`, `byteIndexForX()`, `render()` (placeholder text, selection rect, scrolled text, caret, optional inline clear `X` button).
  - Used directly by `UiModalDialog` (Rename) and `UiAddressBar` (Explorer Search).
- **`UiTextArea : public UiTextControl`**:
  - Multi-line `std::vector<std::string> lines`, `Pos { size_t line; size_t colByte; }` (`caret`, `selAnchor`, `preferredX`), bounded undo/redo stack.
  - Supports **both `readOnly = true` (Metadata viewer) and `readOnly = false` (editable text/JSON/notes)**.
  - Viewport-culled rendering: shapes and renders **only** lines `[firstVisibleLine .. lastVisibleLine]` so multi-thousand-line files stay fast.
  - Embeds vertical & horizontal `UiScrollbar` children, supports `Up`/`Down`/`PgUp`/`PgDn`/`Enter`/`Tab`/`Ctrl+Home`/`Ctrl+End`, `(x, y) → Pos` click / `Shift+Click` / drag / double-click word selection, optional word wrap, and optional line-number gutter.

### G. Theme & Monospace Font Support (`src/ui/ui_theme.{hpp,cpp}`, `src/ui_font.{hpp,cpp}`)
- Move `ThemeColor` and `UiTheme` into `src/ui/ui_theme.{hpp,cpp}` (with `using ExplorerTheme = UiTheme;` alias during migration) so `src/ui/` is 100% self-contained with zero upward dependencies on app headers.
- Add `UiFontSize::Mono` to `UiFontAtlas` (loading Windows `Cascadia Mono` with fallback to `Consolas` / `Courier New`, sized cleanly at ~13 DIPs) so `UiTextArea` renders metadata tables, EXIF tags, JSON, and logs with crisp aligned columns.

### H. Deferred Extension Hooks (Documented in Code, Built Only When Needed)
- **Windows UI Automation (Screen Readers / NVDA / Narrator)**: If full OS accessibility is ever needed, add a single `Win32UiaBridge` (`WM_GETOBJECT` → `IRawElementProviderSimple`) in `src/platform/` that walks `UiWindow`'s `UiComponent` tree reading `accessibleInfo()`, `bounds`, `enabled`, and `UiFocusManager` — requiring zero changes to individual widgets.
- **Hover Tooltips (`UiTooltip`)**: `UiComponent::tooltip` is already reserved; when needed, add a ~40-line hover-dwell timer + `UiTooltip` overlay at the top of `UiWindow`'s Z-order stack.
- **IME / CJK Composition**: If full CJK/IME pre-edit composition is ever needed beyond UTF-8 `onChar()`, plug Win32 `WM_IME_COMPOSITION` into a virtual `UiTextControl::onImeComposition()` hook.
- **User-Customizable Keybindings**: If shortcuts ever become user-configurable, insert a `UiShortcutMap` above `UiWindow::dispatchKey()` translating `UiKeyEvent` → app `WindowCommand`.

---

## 4. Target File Layout (`src/ui/`)

```text
src/ui/                      # Pure, reusable Vulkan UI toolkit (zero app or GLFW dependencies)
├── ui_theme.hpp/.cpp          # ThemeColor, UiTheme (moved from explorer_theme; zero app deps)
├── ui_primitives.hpp          # UiRect, UiVertex, ModalTone, UiMeshBuilder, dip()
├── ui_events.hpp              # GLFW-free UiKey, UiMouseButton, UiCursor, UiMods, UiKey/Mouse/ScrollEvent, UiClipboard
├── ui_glfw_adapter.hpp        # Thin GLFW -> Ui*Event translation at the window boundary
├── ui_component.hpp/.cpp      # UiComponent (bounds, dirty, cursor, UiA11yInfo, tooltip), UiContainer, UiLayoutCtx, UiRenderCtx
├── ui_focus.hpp/.cpp          # UiFocusManager (Tab traversal, focusVisible, modal focus-scope trapping)
├── ui_frame.hpp/.cpp          # UiFrame (bg, border, radius, shadow, opacity, padding)
├── ui_controls.hpp/.cpp       # UiLabel, UiButton, UiScrollbar, UiSplitter, UiProgressBar
├── ui_text_control.hpp/.cpp   # UiTextControl base + UTF-8/word utilities + shared key/clipboard routing
├── ui_text_input.hpp/.cpp     # UiTextInput (: UiTextControl)
├── ui_text_area.hpp/.cpp      # UiTextArea (: UiTextControl) — multi-line editable & read-only
├── ui_popup_menu.hpp/.cpp     # UiPopupMenu (: UiFrame) — generic dropdown/context menus & swatches
├── ui_toast.hpp/.cpp          # UiToast (: UiFrame) — animated 5-tone toast overlay
├── ui_hud.hpp/.cpp            # UiHudPill & UiEmptyCard (: UiFrame) — replaces GDI hud.mat & empty card
├── ui_dialog.hpp/.cpp         # UiDialog, UiModalDialog, UiProgressDialog (: UiFrame)
└── ui_window.hpp/.cpp         # UiWindow (generic top-level root + hover/focus/capture/cursor router + Z-order stack)

src/                         # App-specific windows composing src/ui/
├── metadata_window.hpp/.cpp   # MetadataWindow (: UiWindow) — standalone Vulkan metadata viewer
└── explorer_ui.hpp/.cpp       # App Explorer chrome composed on top of src/ui/ controls & UiPopupMenu
```

### Files Retired After Migration
- `materials/hud.mat` (replaced by `UiHudPill` on `ui.mat`)
- `src/explorer_theme.{hpp,cpp}`, `src/modal_dialog.{hpp,cpp}`, `src/toast_overlay.{hpp,cpp}`, `src/ui_primitives.hpp`, `src/ui_text_input.{hpp,cpp}` (superseded cleanly by `src/ui/*`)
- `src/platform/win32_dialogs.{hpp,cpp}` (`Win32WindowBase`, `NativeMetadataWindow`, `NativeProgressDialog`) and `drawCenteredTextOnRgba` in `win32_audio_text.cpp` (replaced by Vulkan `MetadataWindow`, `UiProgressDialog`, `UiHudPill`, `UiEmptyCard`)
- `hudMaterial`, `hudMaterialInstance`, `hudTexture`, `hudMesh` in `SharedRuntime` & `ExplorerWindow`, and `renderEmptyFolderCardRgba` in `app_types.hpp`

---

## 5. Implementation Order (Clean, Build-Verified Swoop)

1. **Foundation & Leaf Controls**: Create `src/ui/` core (`ui_theme`, `ui_primitives.hpp`, `ui_events.hpp`, `ui_glfw_adapter.hpp`, `ui_component`, `ui_focus`, `ui_frame`, `ui_controls` with `UiLabel`/`UiButton`/`UiScrollbar`/`UiSplitter`/`UiProgressBar`, `UiFontSize::Mono` in `ui_font.{hpp,cpp}`).
2. **Text Controls**: Build `UiTextControl` → `UiTextInput` + `UiTextArea` (full multi-line editing, selection, scrollbars, viewport culling, undo/redo, read-only & editable modes).
3. **Dialogs, Overlays & Generic Window**: Build `UiDialog`, `UiModalDialog`, `UiProgressDialog`, `UiToast`, `UiPopupMenu`, `UiHudPill`, `UiEmptyCard`, and `UiWindow` (Z-order stack, hover/capture/focus/cursor routing).
4. **App Windows & Chrome**: Build standalone Vulkan `MetadataWindow : UiWindow` (`src/metadata_window.{hpp,cpp}`) and migrate Explorer chrome + Image View overlays onto `src/ui/` controls and `UiWindow`.
5. **Integrate & Retire Legacy Code**: Wire `ExplorerWindow` / `SharedRuntime` / `progress_task.hpp` to the new `src/ui/` layer, remove `hud.mat`, GDI text rendering (`drawCenteredTextOnRgba`, `renderEmptyFolderCardRgba`), old `modal_dialog`/`toast_overlay`/`explorer_theme`, and Win32 `NativeMetadataWindow`/`NativeProgressDialog`, update `CMakeLists.txt`, and verify a clean zero-warning Release build (`./build.sh`).
