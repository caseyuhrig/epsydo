#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_icons.hpp"
#include "ui/ui_primitives.hpp"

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
    UiIcon icon = UiIcon::None;
    bool bold = false;        // Primary default action (e.g. "Open")
    bool enabled = true;
    bool checked = false;
    bool radio = false;
    bool isSeparator = false;
    bool isColorSwatchRow = false;
    int colorSwatchCount = 10;
    int selectedColorIndex = 0;
    std::vector<UiMenuItem> submenu;
    std::function<void()> onInvoke;

    bool hasSubmenu() const { return !submenu.empty(); }

    static UiMenuItem separator() {
        UiMenuItem it;
        it.isSeparator = true;
        it.enabled = false;
        return it;
    }

    static UiMenuItem colorSwatchRow(
            std::string label,
            const int selectedColorIndex = 0,
            const int swatchCount = 10) {
        UiMenuItem it;
        it.label = std::move(label);
        it.isColorSwatchRow = true;
        it.selectedColorIndex = selectedColorIndex;
        it.colorSwatchCount = swatchCount;
        it.enabled = true;
        return it;
    }

    static UiMenuItem action(
            const int id,
            std::string label,
            std::string shortcut = {},
            const UiIcon icon = UiIcon::None,
            const bool bold = false,
            const bool enabled = true,
            const bool checked = false,
            const bool radio = false) {
        UiMenuItem it;
        it.actionId = id;
        it.label = std::move(label);
        it.shortcut = std::move(shortcut);
        it.icon = icon;
        it.bold = bold;
        it.enabled = enabled;
        it.checked = checked;
        it.radio = radio;
        return it;
    }

    static UiMenuItem submenuItem(
            std::string label,
            std::vector<UiMenuItem> children,
            const UiIcon icon = UiIcon::None,
            const bool enabled = true) {
        UiMenuItem it;
        it.label = std::move(label);
        it.icon = icon;
        it.enabled = enabled && !children.empty();
        it.submenu = std::move(children);
        return it;
    }
};

struct UiMenuModel {
    std::vector<UiMenuItem> items;
    std::string footerTag;  // Optional muted context tag at the bottom (e.g. "image/single", "any/multi")
    float minWidthDip = 0.0f;
    bool flipUpwardOnOverflow = true;
};

// Computed layout for a single visible popup panel (root menu or cascading submenu).
struct UiMenuPanelLayout {
    UiRect rect;
    std::vector<UiRect> itemRects;
    std::vector<UiRect> colorSwatchRects;
    UiRect footerRect;
    bool hasLeftColumn = false;
    int hoveredIndex = -1;
    int hoveredColorSwatch = -1;
    int openSubmenuIndex = -1;
};

// Renderer abstraction so menus can render via Filament/Vulkan today or any other backend later.
class IUiMenuRenderer {
public:
    virtual ~IUiMenuRenderer() = default;
    virtual void drawPanel(
            const UiMenuPanelLayout& panel,
            const std::vector<UiMenuItem>& items,
            const std::string& footerTag,
            const Theme& theme,
            float dpiScale) = 0;
};

// Default Vulkan/Filament menu renderer using UiMeshBuilder + Cobbletext UiFontAtlas.
class VulkanUiMenuRenderer final : public IUiMenuRenderer {
public:
    VulkanUiMenuRenderer(UiMeshBuilder& mb, UiFontAtlas& font) : mb_(mb), font_(font) {}

    void drawPanel(
            const UiMenuPanelLayout& panel,
            const std::vector<UiMenuItem>& items,
            const std::string& footerTag,
            const Theme& theme,
            float dpiScale) override;

private:
    UiMeshBuilder& mb_;
    UiFontAtlas& font_;
};

// Stateful multi-level popup menu controller (layout, hover, submenus, mouse & keyboard input).
// Owns zero OS or graphics handles; reusable across Explorer, Image View, and future apps.
class UiMenu {
public:
    bool isOpen() const { return open_; }

    void open(UiMenuModel model, float anchorX, float anchorY);
    void close();

    const UiMenuModel& model() const { return model_; }
    const std::vector<UiMenuPanelLayout>& panels() const { return panels_; }

    void layout(int fbWidth, int fbHeight, float dpiScale, UiFontAtlas& font);
    void render(IUiMenuRenderer& renderer, const Theme& theme, float dpiScale) const;

    // Convenience helper to layout + render directly into a Vulkan UiMeshBuilder.
    void renderVulkan(
            UiMeshBuilder& mb,
            UiFontAtlas& font,
            const Theme& theme,
            int fbWidth,
            int fbHeight,
            float dpiScale);

    bool hitTestAnyPanel(float x, float y) const;
    bool hasInteractiveHover() const;

    // Returns true if hover/submenu state changed and UI needs redraw.
    bool onMouseMove(float x, float y, int fbWidth, int fbHeight, float dpiScale, UiFontAtlas& font);

    struct ClickResult {
        bool consumed = false;
        bool closed = false;
        int invokedActionId = 0;
        int selectedColorSwatch = -1;
        std::function<void()> invokedCallback;
    };

    ClickResult onMouseButton(
            float x, float y,
            bool isLeft, bool isPress,
            int fbWidth, int fbHeight,
            float dpiScale,
            UiFontAtlas& font);

    ClickResult onKey(
            UiMenuKey key,
            int fbWidth, int fbHeight,
            float dpiScale,
            UiFontAtlas& font);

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
    int lastLayoutW_ = 0;
    int lastLayoutH_ = 0;
    float lastLayoutDpi_ = 0.0f;
    bool layoutDirty_ = true;
};
