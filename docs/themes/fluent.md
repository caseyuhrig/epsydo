# Fluent Theme (Default / Windows 11)

`epsydo`'s default visual theme tracks the host operating system's light/dark preference and accent color, calibrated to match Windows 11 File Explorer's Fluent 2 design language.

Implementation: [`src/explorer_theme.hpp`](../../src/explorer_theme.hpp), [`src/explorer_theme.cpp`](../../src/explorer_theme.cpp), and tone palettes in [`src/ui_primitives.hpp`](../../src/ui_primitives.hpp).

## Core Characteristics

- **System-adaptive polarity:** Switches automatically between Dark and Light modes via `platform::querySystemThemeInfo()` (`ExplorerTheme::fromWindowsSystem()`).
- **Layered surfaces:**
  - Title bar uses a subtle Mica-Alt-style accent blend (`6%` in dark mode, `5%` in light mode).
  - Active tab, address bar pill, command bar, navigation pane, content grid, and status bar step cleanly across neutral grays.
- **Geometry:** `8 DIP` rounded window corners, `1 DIP` active/inactive outer hairline border (optionally tinted by the Windows DWM accent border setting), and slim hover-expanding scrollbars.
- **Semantic modal & toast tones (`ModalTone`):**
  - `Danger` (red) — errors and destructive operations
  - `Positive` (green) — confirmations, rename, and successful actions
  - `Warning` (amber) — warnings and cautionary notices
  - `Info` (blue) — neutral notices and informational prompts
  - `Custom` (purple) — specialized workflows (e.g., visual similarity)

> **Note:** UX rules such as when to use neutral vs. red buttons or default keyboard focus are theme-independent and defined in [`docs/design/dialogs.md`](../design/dialogs.md).
