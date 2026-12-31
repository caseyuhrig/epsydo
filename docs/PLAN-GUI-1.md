# PLAN-GUI-1: Core Vulkan GUI Toolkit & `explorer_ui` Decomposition

> **Status: Completed.** All phases below have been implemented, `src/explorer/explorer_ui.{hpp,cpp}` and `src/explorer/shared_runtime.{hpp,cpp}` have been retired, and `ExplorerWindow` now inherits `UiWindow` with a `DockLayout` control tree and `UiRuntime`.

This plan captures the next architectural phase for `src/ui/` and `src/explorer/` following the initial layer split (`src/{core,media,ui,explorer,platform}/`), `Theme` rename, `IUiWindowHost` decoupling, breadcrumb/tab models, and `LayoutManager` / `ExplicitLayout` introduction.

See also: [`docs/ui.md`](ui.md) for the broader unified Vulkan UI vision and [`docs/architecture.md`](architecture.md) for the current source layout.

---

## 1. Current Audit: Items Still Misplaced in `src/explorer/explorer_ui.{hpp,cpp}`

Even after extracting `UiTabBar`, `UiBreadcrumbBar`, `UiSearchBox`, `UiToolbar`, `UiDropdownMenu`, `UiTreeView`, `UiScrollbar`, `UiStatusBar`, `UiWindowFrame`, and `ExplorerTileOverlays`, `src/explorer/explorer_ui.{hpp,cpp}` (~520 lines) still carries several misplaced responsibilities:

1. **Tab bar layout unpacking & hit-testing** (`explorer_ui.cpp` L159–L166, L288–L299, L405–L413)
   - `ExplorerRegions` unpacks `UiTabBarLayout` into 6 individual fields (`tabRects`, `tabCloseRects`, `newTabRect`, `btnMinimize`, `btnMaximize`, `btnClose`), re-packs a temporary `UiTabBarLayout` during rendering, and manually hit-tests tabs, close buttons, `+`, and window caption buttons in `hitTestExplorerUi()`.
   - **Target:** Move hit-testing into `src/ui/ui_tab_bar.{hpp,cpp}` (`hitTestUiTabBar` / `UiTabBar::hitTest`) and have `UiTabBar` own its layout directly.

2. **Status bar layout unpacking & hit-testing** (`explorer_ui.cpp` L238–L241, L347–L348, L479–L485)
   - Unpacks `UiStatusBarLayout` into `statusThumbMinus`/`statusThumbPlus`, re-packs it in `buildExplorerUiMesh()`, and hit-tests inline.
   - **Target:** Move hit-testing into `src/ui/ui_status_bar.{hpp,cpp}` and have `UiStatusBar` own its layout directly.

3. **Search box hit-testing** (`explorer_ui.cpp` L309–L314)
   - `searchClearRect` and `searchPill` hit-testing lives inline in `hitTestExplorerUi()`.
   - **Target:** Move into `src/ui/ui_search_box.{hpp,cpp}`.

4. **Split-pane layout & splitter (`navPane` | `navSplitter` | `gridRect`)** (`explorer_ui.cpp` L147–L157, L323–L325, L399–L401)
   - Resizable two-pane layout with min/max clamping, narrow-width auto-collapse (< 420 DIP), 6 DIP drag handle, and 1px divider line is hardcoded inside `ExplorerLayout`.
   - **Target:** Extract a reusable `UiSplitPane` / `SplitLayout` control in `src/ui/`.

5. **Address bar layout & navigation icon button strip** (`explorer_ui.cpp` L168–L199, L301–L305, L432–L440)
   - Back/Forward/Up/Refresh icon buttons + breadcrumb pill + search box are laid out and hit-tested inline inside `ExplorerLayout` / `explorer_ui.cpp`.
   - **Target:** Compose via horizontal `BoxLayout` (`HBoxLayout`) and reusable icon-button controls.

6. **Toolbar dropdown popup wired outside `UiOverlayStack`** (`explorer_ui.cpp` L202–L222, L264–L286, L495–L505)
   - `UiDropdownMenu` manually duplicates overlay responsibilities (top-priority hit-test intercept, outside-click dismissal, floating render above grid & tile overlays) instead of using `UiOverlayStack`, and maintains a second popup menu renderer alongside `UiMenu`.
   - **Target:** Unify dropdown menus with `UiMenu` / `UiOverlayStack` so `ExplorerLayout`, `hitTestExplorerUi()`, and `buildExplorerUiMesh()` contain zero popup special cases.

7. **Hardcoded Windows Fluent icon codepoints** (`explorer_ui.cpp` L20–L37, L432–L439, plus `src/ui/*.cpp`)
   - Raw Segoe Fluent PUA UTF-32 literals (`0xE710`, `0xE72B`, `0xE8AC`, etc.) are scattered across controls and Explorer code alongside ad-hoc `UiMeshBuilder::draw*()` fallbacks.
   - **Target:** Introduce a semantic icon abstraction (`UiIcon`) resolved through `Theme` / platform icon providers for cross-platform (Linux) compatibility.

8. **Explorer toolbar & dropdown item catalogs** (`explorer_ui.cpp` L8–L101)
   - `buildCommandToolbarSpecs()` and `buildDropdownItems()` are genuinely Explorer-specific, but belong with Explorer's command/menu wiring (e.g., `command_router` or an `explorer_menus` builder) rather than mixed into layout/rendering.

---

## 2. Core GUI Abstractions to Implement in `src/ui/`

The root cause of `ExplorerRegions`, `ExplorerUiState`, `ExplorerActionId`, `hitTestExplorerUi()`, and `buildExplorerUiMesh()` still acting as central glue is that most `src/ui/` controls are still stateless free-function sets rather than objects in a component hierarchy.

### 2.1 Base `UiControl` Hierarchy (`src/ui/ui_control.hpp`)
- Abstract base class for all interactive and container UI elements:
  - **Geometry & state:** `bounds()`, `setBounds()`, `visible()`, `enabled()`, `hovered()`, `pressed()`, `focused()`.
  - **Tree ownership:** `parent()`, `children()`, `addChild()`, `removeChild()`.
  - **Layout integration:** `setLayoutManager(std::unique_ptr<LayoutManager>)`, `getLayoutManager()`, `layout(const LayoutContext&)`, `invalidateLayout()`.
  - **Standard virtual lifecycle:**
    - `virtual UiControl* hitTest(float px, float py)` (default walks visible children in reverse z-order, falling back to `this` if `bounds().contains(px, py)`).
    - `virtual void render(UiMeshBuilder& mb, const UiRenderContext& ctx)` (renders self, then visible children).
    - Input hooks: `onMouseDown`, `onMouseMove`, `onMouseUp`, `onMouseLeave`, `onScroll`, `onKey`, `onChar`, `cursorShape()`.
- **Impact:** Eliminates `ExplorerRegions`, central `hitTestExplorerUi()`, central `buildExplorerUiMesh()`, and the giant flat `ExplorerActionId` enum.

### 2.2 Standard Container `LayoutManager`s (`src/ui/layout_manager.hpp` + subclasses)
- Extend `LayoutManager` (alongside `ExplicitLayout`) with reusable container layouts:
  - **`BoxLayout` (`VBoxLayout` / `HBoxLayout`)** — linear stacking with fixed/flex sizing, padding, spacing, and alignment (replaces vertical window band stacking and horizontal address/toolbar row math).
  - **`DockLayout` / `BorderLayout`** — top / bottom / left / right / center regions for standard application windows.
  - **`SplitLayout` (`UiSplitPane`)** — two-pane layout with draggable divider, min/max constraints, and responsive narrow-window collapse.
- Convert existing multi-part `src/ui/` controls (`UiTabBar`, `UiBreadcrumbBar`, `UiSearchBox`, `UiToolbar`, `UiDropdownMenu`, `UiTreeView`, `UiStatusBar`) to subclass `UiControl` and use `ExplicitLayout` (or `BoxLayout`) consistently, matching `UiScrollbar`.

### 2.3 Unified Input, Focus & Pointer-Capture Router (`src/ui/ui_input_router.{hpp,cpp}`)
- Replaces the loose drag/hover/focus booleans currently spread across `ExplorerWindow` and `src/explorer/explorer_input.cpp` (`navSplitterDragging`, `navScrollbarDragging`, `gridScrollbarDragging`, `tabDragging`, `searchFocused`, `explorerPressedHit`).
- Responsibilities:
  - Tracks `hoveredControl_`, `pressedControl_`, `capturedControl_` (for drags that leave control bounds), and `focusedControl_` (for keyboard routing).
  - Dispatches pointer/key/scroll events through `UiOverlayStack` first, then down the `UiControl` tree.
  - Queries the active hovered/captured control for `cursorShape()` and updates the host cursor automatically.

### 2.4 Unified Popup & Overlay Layer
- Unify `UiDropdownMenu` (including optional custom rows like the color swatch picker) with `UiMenu` and route all floating popups through `UiOverlayStack`.
- Removes popup layout, hit-test priority, dismissal, and top-layer drawing from `ExplorerLayout` and `explorer_ui.cpp`.

### 2.5 Semantic Icon Abstraction (`src/ui/ui_icons.{hpp,cpp}`)
- Define platform-independent semantic icon IDs (`enum class UiIcon`: `New`, `Rename`, `Delete`, `Sort`, `ViewGrid`, `ViewGallery`, `Filter`, `Tools`, `Back`, `Forward`, `Up`, `Refresh`, `Search`, `Close`, `Minimize`, `Maximize`, `Restore`, `ChevronRight`, `ChevronDown`, `Pin`, `Check`, etc.).
- Resolve `UiIcon` through `Theme` / font glyph mapping (Segoe Fluent Icons on Windows, icon font or vector/SVG paths on Linux) with built-in vector fallback in one place.

### 2.6 Generic `UiWindow` Base Class (`src/ui/ui_window.{hpp,cpp}`)
- Factors reusable borderless Vulkan window plumbing out of `ExplorerWindow`:
  - Root `UiControl` container + `LayoutManager`
  - `UiWindowFrame` (resize-edge hit-testing, 1px rounded active/inactive border, caption drag region)
  - `Theme`, `UiOverlayStack`, `UiInputRouter`, and `IUiWindowHost` implementation
- Enables future desktop apps (Settings, Metadata Inspector, Image Viewer, Text Editor, Terminal, etc.) to subclass `UiWindow` and get theming, chrome, overlays, layout, and input routing automatically.

---

## 3. Recommended Execution Order

1. **Phase 1 — `UiControl` Base & Core Layouts**
   - Add `UiControl` (`src/ui/ui_control.hpp`) and container layouts (`BoxLayout`, `SplitLayout`, `DockLayout`).
   - Add `UiIcon` (`src/ui/ui_icons.{hpp,cpp}`) to eliminate raw Fluent hex codepoints across `src/ui/` and `src/explorer/`.

2. **Phase 2 — Convert Existing `src/ui/` Controls to `UiControl`**
   - Convert `UiScrollbar`, `UiTabBar`, `UiBreadcrumbBar`, `UiSearchBox`, `UiToolbar`, `UiTreeView`, `UiStatusBar`, and `UiSplitPane` into stateful `UiControl` subclasses owning their own `LayoutManager` (`ExplicitLayout` / `BoxLayout`), `hitTest()`, and `render()`.
   - Eliminate all `ExplorerRegions` unpacking/re-packing glue.

3. **Phase 3 — Unified Input Router & Popup Overlays**
   - Introduce `UiInputRouter` (hover, focus, pointer capture, cursor shape).
   - Move toolbar dropdown popups onto `UiOverlayStack` (unifying with `UiMenu`).
   - Migrate drag/hover/focus state out of `ExplorerWindow` and `explorer_input.cpp` into their owning controls.

4. **Phase 4 — `UiWindow` Base & `explorer_ui` Retirement**
   - Extract generic `UiWindow` in `src/ui/ui_window.{hpp,cpp}`.
   - Have `ExplorerWindow` inherit/compose `UiWindow` with Explorer's toolbar/menu command bindings, retiring `ExplorerRegions`, `ExplorerUiState`, `ExplorerActionId`, and `explorer_ui.{hpp,cpp}` as a monolithic chrome layer.

---

## 4. Verification Criteria (Per Phase)

- `src/core/`, `src/media/`, and `src/ui/` maintain **zero** `#include "explorer/..."` dependencies.
- All automated data-safety tests pass (`./build.sh --test`).
- Release build compiles cleanly with zero errors (`./build.sh`).
- Visual parity and interactive behavior (tab drag/tear-off, breadcrumbs, search selection/caret, splitter drag, scrollbars, toolbar dropdowns + color filter swatches, minimal mode, modals, toasts, context menus) verified in `epsydo.exe`.
