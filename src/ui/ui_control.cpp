#include "ui/ui_control.hpp"
#include "ui/ui_input_router.hpp"
#include "ui/ui_window_host.hpp"

#include <algorithm>

void UiControl::setVisible(const bool v) {
    if (visible_ == v) return;
    visible_ = v;
    if (!visible_ && inputRouter_ != nullptr) {
        inputRouter_->detachSubtree(this);
    }
    invalidateLayout();
}

void UiControl::setEnabled(const bool e) {
    if (enabled_ == e) return;
    enabled_ = e;
    if (!enabled_ && inputRouter_ != nullptr) {
        inputRouter_->detachSubtree(this);
    }
    markDirty();
}

bool UiControl::isEffectivelyVisible() const {
    for (const UiControl* c = this; c != nullptr; c = c->parent_) {
        if (!c->visible_) return false;
    }
    return true;
}

bool UiControl::isEffectivelyEnabled() const {
    for (const UiControl* c = this; c != nullptr; c = c->parent_) {
        if (!c->enabled_) return false;
    }
    return true;
}

bool UiControl::canReceiveFocus() const {
    return focusable_ && isEffectivelyVisible() && isEffectivelyEnabled();
}

void UiControl::setSizeHint(const UiSizeHint& hint) {
    sizeHint_ = hint;
    invalidateLayout();
}

void UiControl::setFocused(const bool f) {
    if (focused_ == f) return;
    focused_ = f;
    markDirty();
}

void UiControl::setSelected(const bool s) {
    if (selected_ == s) return;
    selected_ = s;
    markDirty();
}

void UiControl::setHovered(const bool h) {
    if (hovered_ == h) return;
    hovered_ = h;
    markDirty();
}

void UiControl::setPressed(const bool p) {
    if (pressed_ == p) return;
    pressed_ = p;
    markDirty();
}

UiControl* UiControl::addChild(std::unique_ptr<UiControl> child) {
    if (child == nullptr) return nullptr;
    child->parent_ = this;
    UiControl* raw = child.get();
    children_.push_back(std::move(child));
    if (inputRouter_ != nullptr || windowHost_ != nullptr) {
        raw->bindEventContext(inputRouter_, windowHost_);
    }
    invalidateLayout();
    return raw;
}

std::unique_ptr<UiControl> UiControl::removeChild(UiControl* child) {
    for (auto it = children_.begin(); it != children_.end(); ++it) {
        if (it->get() == child) {
            std::unique_ptr<UiControl> owned = std::move(*it);
            children_.erase(it);
            if (inputRouter_ != nullptr) {
                inputRouter_->detachSubtree(owned.get());
            }
            owned->bindEventContext(nullptr, nullptr);
            owned->parent_ = nullptr;
            invalidateLayout();
            return owned;
        }
    }
    return nullptr;
}

void UiControl::clearChildren() {
    if (children_.empty()) return;
    for (auto& c : children_) {
        if (c != nullptr) {
            if (inputRouter_ != nullptr) inputRouter_->detachSubtree(c.get());
            c->bindEventContext(nullptr, nullptr);
            c->parent_ = nullptr;
        }
    }
    children_.clear();
    invalidateLayout();
}

void UiControl::bindEventContext(UiInputRouter* router, IUiWindowHost* host) {
    inputRouter_ = router;
    windowHost_ = host;
    for (auto& c : children_) {
        if (c != nullptr) c->bindEventContext(router, host);
    }
}

void UiControl::capturePointer() {
    if (inputRouter_ != nullptr) inputRouter_->capturePointer(this);
}

void UiControl::releasePointer() {
    if (inputRouter_ != nullptr) inputRouter_->releasePointer(this);
}

void UiControl::requestFocus() {
    if (inputRouter_ != nullptr) inputRouter_->setFocus(this);
}

void UiControl::clearFocus() {
    if (inputRouter_ != nullptr && inputRouter_->focused() == this) {
        inputRouter_->clearFocus();
    }
}

void UiControl::markDirty() {
    if (windowHost_ != nullptr) windowHost_->markUiDirty();
}

void UiControl::setLayoutManager(std::unique_ptr<LayoutManager> lm) {
    layoutManager_ = std::move(lm);
    invalidateLayout();
}

void UiControl::invalidateLayout() {
    if (layoutManager_ != nullptr) {
        layoutManager_->invalidate();
    }
    if (parent_ != nullptr) {
        parent_->invalidateLayout();
    }
}

void UiControl::layout(const LayoutContext& ctx) {
    bounds_ = ctx.bounds;
    if (layoutManager_ != nullptr) {
        layoutManager_->layout(ctx);
    }
}

void UiControl::render(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    if (!visible_ || !bounds_.valid()) return;
    renderSelf(mb, ctx);
    for (auto& child : children_) {
        if (child != nullptr && child->visible()) {
            child->render(mb, ctx);
        }
    }
}

UiControl* UiControl::hitTest(const float px, const float py) {
    if (!visible_ || !bounds_.valid() || !bounds_.contains(px, py)) {
        return nullptr;
    }
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) {
        if (*it == nullptr || !(*it)->visible()) continue;
        if (UiControl* hit = (*it)->hitTest(px, py)) {
            return hit;
        }
    }
    return this;
}

void UiPanel::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const float rad = dip(cornerRadiusDip, ctx.dpiScale);
    if (background.a > 0) {
        mb.rect(bounds(), background, rad);
    }
    if (border.a > 0 && borderThicknessPx > 0.0f) {
        mb.rect(bounds(), border, rad, borderThicknessPx);
    }
}
