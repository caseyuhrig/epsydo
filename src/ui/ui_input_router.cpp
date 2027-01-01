#include "ui/ui_input_router.hpp"

void UiInputRouter::releasePointer(UiControl* control) {
    if (control == nullptr || captured_ == control) {
        captured_ = nullptr;
    }
}

void UiInputRouter::setFocus(UiControl* control) {
    if (focused_ == control) return;
    UiControl* prev = focused_;
    focused_ = control;
    if (prev != nullptr) {
        prev->onFocusLost();
    }
}

void UiInputRouter::clearFocus() {
    setFocus(nullptr);
}

void UiInputRouter::clearAll() {
    if (hovered_ != nullptr) {
        hovered_->onMouseLeave();
    }
    UiControl* prevFocused = focused_;
    hovered_ = nullptr;
    pressed_ = nullptr;
    captured_ = nullptr;
    focused_ = nullptr;
    if (prevFocused != nullptr) {
        prevFocused->onFocusLost();
    }
}

void UiInputRouter::dispatchMouseLeave(IUiWindowHost* host) {
    if (captured_ != nullptr) return;
    if (hovered_ != nullptr) {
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

void UiInputRouter::updateHover(const float x, const float y) {
    UiControl* next = (root_ != nullptr) ? root_->hitTest(x, y) : nullptr;
    if (next == hovered_) return;
    if (hovered_ != nullptr) {
        hovered_->onMouseLeave();
    }
    hovered_ = next;
}

bool UiInputRouter::dispatchMouseMove(IUiWindowHost* host, const float x, const float y) {
    if (host != nullptr && overlays_ != nullptr && captured_ == nullptr) {
        if (overlays_->dispatchCursorPos(*host, x, y)) {
            if (hovered_ != nullptr) {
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
    if (focused_ != nullptr && focused_ != target) {
        clearFocus();
    }
    hovered_ = target;
    pressed_ = target;
    if (target == nullptr) return false;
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
    pressed_ = nullptr;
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
    if (focused_ != nullptr && focused_->onKey(key, scancode, action, mods)) {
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
    if (focused_ != nullptr && focused_->onChar(codepoint)) {
        return true;
    }
    return false;
}

platform::CursorShape UiInputRouter::desiredCursor() const {
    if (captured_ != nullptr) return captured_->cursorShape();
    if (hovered_ != nullptr) return hovered_->cursorShape();
    return platform::CursorShape::Arrow;
}
