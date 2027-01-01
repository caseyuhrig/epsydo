#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Data model interface for the generic clickable breadcrumb bar control.
// Any hierarchy (file paths, archive paths, settings pages, etc.) can implement
// IUiBreadcrumbModel without allocating temporary string vectors per frame.
class IUiBreadcrumbModel {
public:
    virtual ~IUiBreadcrumbModel() = default;
    virtual size_t segmentCount() const = 0;
    virtual const std::string& segmentLabel(size_t index) const = 0;
};

// Simple string-list implementation of IUiBreadcrumbModel.
class UiBreadcrumbListModel final : public IUiBreadcrumbModel {
public:
    std::vector<std::string> labels;

    size_t segmentCount() const override { return labels.size(); }
    const std::string& segmentLabel(const size_t index) const override { return labels[index]; }
};

// Reusable filesystem-path implementation of IUiBreadcrumbModel (usable in File Explorer,
// file pickers, archive browsers, etc.).
class UiFilePathBreadcrumbModel final : public IUiBreadcrumbModel {
public:
    struct Segment {
        std::string label;
        std::filesystem::path targetPath;
    };

    void setPath(const std::filesystem::path& dirPath);
    void clear() { segments_.clear(); }
    bool empty() const { return segments_.empty(); }

    size_t segmentCount() const override { return segments_.size(); }
    const std::string& segmentLabel(const size_t index) const override { return segments_[index].label; }
    const std::filesystem::path& targetPath(const size_t index) const { return segments_[index].targetPath; }
    const std::vector<Segment>& segments() const { return segments_; }

private:
    std::vector<Segment> segments_;
};

class UiBreadcrumbBar;

class BreadcrumbBarLayout final : public ExplicitLayout {
public:
    explicit BreadcrumbBarLayout(UiBreadcrumbBar& bar) : bar_(bar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiBreadcrumbBar& bar_;
};

class UiBreadcrumbBar : public UiControl {
public:
    UiBreadcrumbBar();
    ~UiBreadcrumbBar() override = default;

    const IUiBreadcrumbModel* model = nullptr;
    int hoveredSegmentIndex = -1;
    std::vector<UiRect> segmentRects;
    std::function<void(int segmentIndex, bool middleClick)> onSegmentClicked;

    int hitTestSegment(float px, float py) const;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    int pressedSegment_ = -1;
    bool pressedMiddle_ = false;
};
