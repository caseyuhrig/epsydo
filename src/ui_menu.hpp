#pragma once

#include "explorer_theme.hpp"
#include "ui_font.hpp"
#include "ui_primitives.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

enum class UiMenuKey {
    None,
    Up,
    Down,
    Left,
    Right,
    Enter,
    Escape,
};

// Pure platform- and renderer-agnostic menu item descriptor.
// Reusable for context menus, toolbar dropdowns, and future menu bars.
struct UiMenuItem {
    int actionId = 0;
    std::string label;
    std::string shortcut;
    uint32_t iconGlyph = 0;   // Optional Segoe Fluent / icon font codepoint (0 = none)
    bool bold = false;        // Primary default action (e.g. "Open")
    bool enabled = true;
    bool checked = false;
    bool radio = false;
    bool isSeparator = false;
    std::vector<UiMenuItem> submenu;
    std::function<void()> onInvoke;

    bool hasSubmenu() const { return !submenu.empty(); }

    static UiMenuItem separator() {
        UiMenuItem it;
        it.isSeparator = true;
        it.enabled = false;
        return it;
    }

    static UiMenuItem action(
            const int id,
            std::string label,
            std::string shortcut = {},
            const uint32_t iconGlyph = 0,
            const bool bold = false,
            const bool enabled = true,
            const bool checked = false,
            const bool radio = false) {
        UiMenuItem it;
        it.actionId = id;
        it.label = std::move(label);
        it.shortcut = std::move(shortcut);
        it.iconGlyph = iconGlyph;
        it.bold = bold;
        it.enabled = enabled;
        it.checked = checked;
        it.radio = radio;
        return it;
    }

    static UiMenuItem submenuItem(
            std::string label,
            std::vector<UiMenuItem> children,
            const uint32_t iconGlyph = 0,
            const bool enabled = true) {
        UiMenuItem it;
        it.label = std::move(label);
        it.iconGlyph = iconGlyph;
        it.enabled = enabled && !children.empty();
        it.submenu = std::move(children);
        return it;
    }
};

struct UiMenuModel {
    std::vector<UiMenuItem> items;
    std::string footerTag;  // Optional muted context tag at the bottom (e.g. "image/single", "any/multi")
};

// Computed layout for a single visible popup panel (root menu or cascading submenu).
struct UiMenuPanelLayout {
    UiRect rect;
    std::vector<UiRect> itemRects;
    UiRect footerRect;
    bool hasLeftColumn = false;
    int hoveredIndex = -1;
    int openSubmenuIndex = -1;
};

// Abstract renderer hook so UiMenu can render through Vulkan (UiMeshBuilder), Linux, or any future backend.
class IUiMenuRenderer {
public:
    virtual ~IUiMenuRenderer() = default;
    virtual void drawPanel(
            const UiMenuPanelLayout& panel,
            const std::vector<UiMenuItem>& items,
            const std::string& footerTag,
            const ExplorerTheme& theme,
            float dpiScale) = 0;
};

// Default cross-platform Vulkan/Filament renderer backed by UiMeshBuilder + UiFontAtlas.
class VulkanUiMenuRenderer final : public IUiMenuRenderer {
public:
    VulkanUiMenuRenderer(UiMeshBuilder& mb, UiFontAtlas& font)
            : mb_(mb), font_(font) {}

    void drawPanel(
            const UiMenuPanelLayout& panel,
            const std::vector<UiMenuItem>& items,
            const std::string& footerTag,
            const ExplorerTheme& theme,
            float dpiScale) override;

private:
    UiMeshBuilder& mb_;
    UiFontAtlas& font_;
};

// Generic, non-blocking popup menu widget supporting separators, icons, bold default items,
// check/radio indicators, shortcuts, and cascading "Menu Item >" submenus.
class UiMenu {
public:
    bool isOpen() const { return open_; }
    const UiMenuModel& model() const { return model_; }

    void open(UiMenuModel model, float anchorX, float anchorY);
    void close();

    // Recomputes panel geometry inside (fbWidth, fbHeight) without scrolling (flipping near edges).
    void layout(int fbWidth, int fbHeight, float dpiScale, UiFontAtlas& font);

    // Renders all open menu panels (root + cascading submenus) via the supplied backend renderer.
    void render(IUiMenuRenderer& renderer, const ExplorerTheme& theme, float dpiScale) const;

    // Convenience helper to draw directly into a Vulkan UiMeshBuilder.
    void renderVulkan(
            UiMeshBuilder& mb,
            UiFontAtlas& font,
            const ExplorerTheme& theme,
            int fbWidth,
            int fbHeight,
            float dpiScale);

    // Returns true if (x, y) is inside any open panel.
    bool hitTestAnyPanel(float x, float y) const;

    // Mouse hover handler: updates hover highlight & cascading submenu stack. Returns true if visual state changed.
    bool onMouseMove(float x, float y, int fbWidth, int fbHeight, float dpiScale, UiFontAtlas& font);

    struct ClickResult {
        bool consumed = false;
        bool closed = false;
        int invokedActionId = 0;
        std::function<void()> invokedCallback;
    };

    // Mouse press/release handler. Clicking outside closes the menu. Clicking a leaf item closes & returns it.
    ClickResult onMouseButton(
            float x, float y, bool isLeft, bool isPress,
            int fbWidth, int fbHeight, float dpiScale, UiFontAtlas& font);

    // Keyboard navigation (Up/Down/Left/Right/Enter/Esc).
    ClickResult onKey(UiMenuKey key, int fbWidth, int fbHeight, float dpiScale, UiFontAtlas& font);

    // Read-only access to laid-out panels (for tests / diagnostics).
    const std::vector<UiMenuPanelLayout>& panels() const { return panels_; }

private:
    const std::vector<UiMenuItem>* itemsForLevel(size_t level) const;
    void layoutPanelAt(
            size_t level,
            const std::vector<UiMenuItem>& items,
            const std::string& footerTag,
            float preferredX,
            float preferredY,
            const UiRect* parentItemRect,
            int fbWidth,
            int fbHeight,
            float dpiScale,
            UiFontAtlas& font);

    bool open_ = false;
    UiMenuModel model_;
    float anchorX_ = 0.0f;
    float anchorY_ = 0.0f;
    std::vector<UiMenuPanelLayout> panels_;
    bool layoutDirty_ = true;
    int lastLayoutW_ = 0;
    int lastLayoutH_ = 0;
    float lastLayoutDpi_ = 1.0f;
};
