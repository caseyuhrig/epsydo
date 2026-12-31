#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_scrollbar.hpp"

#include <cstdint>
#include <string>
#include <vector>

// Generic indented collapsible tree-view sidebar control (with icons, expand chevrons,
// optional pin badge, hover/selection highlight, and owned slim vertical scrollbar).
struct UiTreeRow {
    uint64_t nodeId = 0;
    std::string label;
    int depth = 0;
    int iconLayer = -1;
    bool hasChildren = false;
    bool expanded = false;
    bool isPinned = false;
    bool selected = false;
};

struct UiTreeHit {
    enum class Kind { None, Scrollbar, ToggleExpand, Activate };
    Kind kind = Kind::None;
    int rowIndex = -1;
    uint64_t nodeId = 0;
    UiScrollbarPart scrollbarPart = UiScrollbarPart::None;
};

class UiTreeView;

class TreeViewLayout final : public ExplicitLayout {
public:
    explicit TreeViewLayout(UiTreeView& tree) : tree_(tree) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiTreeView& tree_;
};

class UiTreeView : public UiControl {
public:
    UiTreeView();
    ~UiTreeView() override = default;

    const std::vector<UiTreeRow>* rows = nullptr;
    float scrollY = 0.0f;
    float rowHeight = 28.0f;
    float maxScrollY = 0.0f;
    int hoveredRowIndex = -1;

    UiScrollbar scrollbar;

    UiTreeHit hitTestPart(float px, float py) const;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;
};
