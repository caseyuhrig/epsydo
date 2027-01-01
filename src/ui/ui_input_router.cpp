#include "ui/ui_input_router.hpp"

#include <algorithm>
#include <vector>

namespace {

bool isInSubtree(const UiControl* node, const UiControl* ancestor) {
    for (const UiControl* c = node; c != nullptr; c = c->parent()) {
        if (c == ancestor) return true;
    }
    return false;
}

void collectFocusableControls(UiControl* node, std::vector<UiControl*>& out) {
    if (node == nullptr || !node->visible() || !node->enabled()) return;
    if (node->focusable()) {
        out.push_back(node);
    }
    for (const auto& child : node->children()) {
        collectFocusableControls(child.get(), out);
    }
}

}  // namespace

void UiInputRouter::releasePointer(UiControl* control) {
    if (control == nullptr || captured_ == control) {
        captured_ = nullptr;
    }
}

void UiInputRouter::setFocus(UiControl* control) {
    if (control != nullptr && !control->canReceiveFocus()) {
        return;
    }
    if (focused_ == control) return;
    UiControl* prev = focused_;
    focused_ = control;
    if (prev != nullptr) {
        prev->setFocused(false);
        prev->onFocusLost();
    }
    if (focused_ != nullptr) {
        focused_->setFocused(true);
        focused_->onFocusGained();
    }
}

void UiInputRouter::clearFocus() {
    setFocus(nullptr);
}

UiControl* UiInputRouter::focusNext(const bool wrap) {
    if (root_ == nullptr) return nullptr;
    std::vector<UiControl*> list;
    collectFocusableControls(root_, list);
    if (list.empty()) {
        clearFocus();
        return nullptr;
    }
    std::stable_sort(list.begin(), list.end(), [](const UiControl* a, const UiControl* b) {
        return a->tabIndex() < b->tabIndex();
    });
    const auto it = std::find(list.begin(), list.end(), focused_);
    if (it == list.end()) {
        setFocus(list.front());
        return focused_;
    }
    const size_t idx = static_cast<size_t>(it - list.begin());
    if (idx + 1 < list.size()) {
        setFocus(list[idx + 1]);
    } else if (wrap) {
        setFocus(list.front());
    }
    return focused_;
}

UiControl* UiInputRouter::focusPrev(const bool wrap) {
    if (root_ == nullptr) return nullptr;
    std::vector<UiControl*> list;
    collectFocusableControls(root_, list);
    if (list.empty()) {
        clearFocus();
        return nullptr;
    }
    std::stable_sort(list.begin(), list.end(), [](const UiControl* a, const UiControl* b) {
        return a->tabIndex() < b->tabIndex();
    });
    const auto it = std::find(list.begin(), list.end(), focused_);
    if (it == list.end()) {
        setFocus(list.back());
        return focused_;
    }
    const size_t idx = static_cast<size_t>(it - list.begin());
    if (idx > 0) {
        setFocus(list[idx - 1]);
    } else if (wrap) {
        setFocus(list.back());
    }
    return focused_;
}

void UiInputRouter::clearAll() {
    if (hovered_ != nullptr) {
        hovered_->setHovered(false);
        hovered_->onMouseLeave();
    }
    if (pressed_ != nullptr) {
        pressed_->setPressed(false);
    }
    UiControl* prevFocused = focused_;
    hovered_ = nullptr;
    pressed_ = nullptr;
    captured_ = nullptr;
    focused_ = nullptr;
    if (prevFocused != nullptr) {
        prevFocused->setFocused(false);
        prevFocused->onFocusLost();
    }
}

void UiInputRouter::dispatchMouseLeave(IUiWindowHost* host) {
    if (captured_ != nullptr) return;
    if (hovered_ != nullptr) {
        hovered_->setHovered(false);
        hovered_->onMouseLeave();
        hovered_ = nullptr;
    }
    if (host != nullptr) {
        host->setUiCursorShape(platform::CursorShape::Arrow);
    }
}

void UiInputRouter::detachControl(const UiControl* control) {
    if (control == nullptr) return;
    if (hovered_ == control) hovered_ = nullptr;
    if (pressed_ == control) pressed_ = nullptr;
    if (captured_ == control) captured_ = nullptr;
    if (focused_ == control) focused_ = nullptr;
}

void UiInputRouter::detachSubtree(const UiControl* subtreeRoot) {
    if (subtreeRoot == nullptr) return;
    if (hovered_ != nullptr && isInSubtree(hovered_, subtreeRoot)) {
        UiControl* prev = hovered_;
        hovered_ = nullptr;
        prev->setHovered(false);
        prev->onMouseLeave();
    }
    if (pressed_ != nullptr && isInSubtree(pressed_, subtreeRoot)) {
        UiControl* prev = pressed_;
        pressed_ = nullptr;
        prev->setPressed(false);
    }
    if (captured_ != nullptr && isInSubtree(captured_, subtreeRoot)) {
        captured_ = nullptr;
    }
    if (focused_ != nullptr && isInSubtree(focused_, subtreeRoot)) {
        UiControl* prev = focused_;
        focused_ = nullptr;
        prev->setFocused(false);
        prev->onFocusLost();
    }
}

void UiInputRouter::updateHover(const float x, const float y) {
    UiControl* next = (root_ != nullptr) ? root_->hitTest(x, y) : nullptr;
    if (next != nullptr && !next->isEffectivelyEnabled()) {
        next = nullptr;
    }
    if (next == hovered_) return;
    if (hovered_ != nullptr) {
        hovered_->setHovered(false);
        hovered_->onMouseLeave();
    }
    hovered_ = next;
    if (hovered_ != nullptr) {
        hovered_->setHovered(true);
    }
}

bool UiInputRouter::dispatchMouseMove(IUiWindowHost* host, const float x, const float y) {
    if (host != nullptr && overlays_ != nullptr && captured_ == nullptr) {
        if (overlays_->dispatchCursorPos(*host, x, y)) {
            if (hovered_ != nullptr) {
                hovered_->setHovered(false);
                hovered_->onMouseLeave();
                hovered_ = nullptr;
            }
            return true;
        }
    }

    if (captured_ != nullptr) {
        const bool handled = captured_->onMouseMove(x, y);
        if (host != nullptr) {
            host->setUiCursorShape(desiredCursor());
        }
        return handled;
    }

    updateHover(x, y);
    const bool handled = (hovered_ != nullptr) && hovered_->onMouseMove(x, y);
    if (host != nullptr) {
        host->setUiCursorShape(desiredCursor());
    }
    return handled;
}

bool UiInputRouter::dispatchMouseDown(
        IUiWindowHost* host, const float x, const float y, const int button, const int mods) {
    if (host != nullptr && overlays_ != nullptr && captured_ == nullptr) {
        if (overlays_->dispatchMouseButton(*host, button, 1 /*GLFW_PRESS*/, mods, x, y)) {
            return true;
        }
    }

    UiControl* target = (captured_ != nullptr)
            ? captured_
            : ((root_ != nullptr) ? root_->hitTest(x, y) : nullptr);
    if (target != nullptr && !target->isEffectivelyEnabled()) {
        target = nullptr;
    }
    if (focused_ != nullptr && focused_ != target) {
        clearFocus();
    }
    if (hovered_ != target) {
        if (hovered_ != nullptr) {
            hovered_->setHovered(false);
            hovered_->onMouseLeave();
        }
        hovered_ = target;
        if (hovered_ != nullptr) {
            hovered_->setHovered(true);
        }
    }
    if (pressed_ != nullptr && pressed_ != target) {
        pressed_->setPressed(false);
    }
    pressed_ = target;
    if (target == nullptr) return false;
    target->setPressed(true);
    return target->onMouseDown(x, y, button, mods);
}

bool UiInputRouter::dispatchMouseUp(
        IUiWindowHost* host, const float x, const float y, const int button, const int mods) {
    if (host != nullptr && overlays_ != nullptr && captured_ == nullptr) {
        if (overlays_->dispatchMouseButton(*host, button, 0 /*GLFW_RELEASE*/, mods, x, y)) {
            return true;
        }
    }

    UiControl* target = (captured_ != nullptr) ? captured_ : pressed_;
    if (pressed_ != nullptr) {
        pressed_->setPressed(false);
        pressed_ = nullptr;
    }
    if (target == nullptr) {
        updateHover(x, y);
        return false;
    }
    const bool handled = target->onMouseUp(x, y, button, mods);
    if (captured_ == nullptr) {
        updateHover(x, y);
    }
    if (host != nullptr) {
        host->setUiCursorShape(desiredCursor());
    }
    return handled;
}

bool UiInputRouter::dispatchScroll(IUiWindowHost* host, const float dx, const float dy) {
    if (host != nullptr && overlays_ != nullptr) {
        if (overlays_->dispatchScroll(*host, dx, dy)) {
            return true;
        }
    }
    UiControl* target = (captured_ != nullptr) ? captured_ : hovered_;
    while (target != nullptr) {
        if (target->onScroll(dx, dy)) return true;
        target = target->parent();
    }
    return false;
}

bool UiInputRouter::dispatchKey(
        IUiWindowHost* host, const int key, const int scancode, const int action, const int mods) {
    if (host != nullptr && overlays_ != nullptr) {
        if (overlays_->dispatchKey(*host, key, scancode, action, mods)) {
            return true;
        }
    }
    if (focused_ != nullptr && focused_->canReceiveFocus() &&
        focused_->onKey(key, scancode, action, mods)) {
        return true;
    }
    return false;
}

bool UiInputRouter::dispatchChar(IUiWindowHost* host, const uint32_t codepoint) {
    if (host != nullptr && overlays_ != nullptr) {
        if (overlays_->dispatchChar(*host, codepoint)) {
            return true;
        }
    }
    if (focused_ != nullptr && focused_->canReceiveFocus() &&
        focused_->onChar(codepoint)) {
        return true;
    }
    return false;
}

platform::CursorShape UiInputRouter::desiredCursor() const {
    if (captured_ != nullptr) return captured_->cursorShape();
    if (hovered_ != nullptr) return hovered_->cursorShape();
    return platform::CursorShape::Arrow;
}
