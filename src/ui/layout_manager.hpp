#pragma once

#include "ui/ui_primitives.hpp"

#include <memory>

class UiFontAtlas;
struct Theme;

// Common context passed to any LayoutManager::layout() call.
struct LayoutContext {
    UiRect bounds;
    float dpiScale = 1.0f;
    const Theme* theme = nullptr;
    UiFontAtlas* font = nullptr;
};

// Base interface for layout strategies (ExplicitLayout, and future VBoxLayout,
// HBoxLayout, SplitLayout, FlowLayout, etc.). Any window or multi-part control
// can own a LayoutManager and invoke layout(ctx) whenever bounds, DPI, or state change.
class LayoutManager {
public:
    virtual ~LayoutManager() = default;

    // Computes child/sub-part geometry inside ctx.bounds.
    virtual void layout(const LayoutContext& ctx) = 0;

    void invalidate() { dirty_ = true; }
    bool isDirty() const { return dirty_; }

    // Runs layout(ctx) only when invalidated or when bounds/DPI changed.
    bool layoutIfNeeded(const LayoutContext& ctx) {
        if (!dirty_ &&
            ctx.dpiScale == lastCtx_.dpiScale &&
            ctx.bounds.x0 == lastCtx_.bounds.x0 &&
            ctx.bounds.y0 == lastCtx_.bounds.y0 &&
            ctx.bounds.x1 == lastCtx_.bounds.x1 &&
            ctx.bounds.y1 == lastCtx_.bounds.y1) {
            return false;
        }
        layout(ctx);
        lastCtx_ = ctx;
        dirty_ = false;
        return true;
    }

    const LayoutContext& lastContext() const { return lastCtx_; }

protected:
    void markClean(const LayoutContext& ctx) {
        lastCtx_ = ctx;
        dirty_ = false;
    }

private:
    LayoutContext lastCtx_{};
    bool dirty_ = true;
};

// Base class for explicit (manual arithmetic) layouts. Subclasses override
// computeExplicit(ctx) to position sub-regions directly while adhering to the
// standard LayoutManager contract.
class ExplicitLayout : public LayoutManager {
public:
    void layout(const LayoutContext& ctx) final {
        computeExplicit(ctx);
        markClean(ctx);
    }

protected:
    virtual void computeExplicit(const LayoutContext& ctx) = 0;
};
