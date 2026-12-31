#include "ui_overlay.h"
#include "explorer_window.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <utility>

namespace {

std::string encodeUtf8Codepoint(const unsigned int codepoint) {
    std::string utf8;
    if (codepoint < 0x80u) {
        utf8.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800u) {
        utf8.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint < 0x10000u) {
        utf8.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0x10FFFFu) {
        utf8.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    return utf8;
}

}  // namespace

// =============================================================================
// ToastOverlay
// =============================================================================

void ToastOverlay::show(
        const std::string& title,
        const std::string& message,
        const ModalTone tone,
        const int holdMs,
        const bool playChime) {
    if (title.empty() && message.empty()) return;
    const bool updateInPlace = active_ && !playChime && title_ == title;
    title_ = title;
    message_ = message;
    tone_ = tone;
    active_ = true;
    elapsedMs_ = updateInPlace ? std::min(elapsedMs_, FADE_IN_MS) : 0;
    holdMs_ = std::max(500, holdMs);
    lastTick_ = std::chrono::steady_clock::now();
    hovered_ = false;
    closeHovered_ = false;
}

void ToastOverlay::dismiss() {
    if (!active_ && title_.empty() && message_.empty()) return;
    active_ = false;
    title_.clear();
    message_.clear();
    elapsedMs_ = 0;
    layout_ = {};
    hovered_ = false;
    closeHovered_ = false;
}

bool ToastOverlay::isAnimating(const bool modalBlocking) const {
    if (!isActive() || modalBlocking) return false;
    if (elapsedMs_ < FADE_IN_MS) return true;
    if (!hovered_ && elapsedMs_ >= FADE_IN_MS + holdMs_) return true;
    return false;
}

void ToastOverlay::currentAnim(const float dpi, float& outOpacity, float& outYOffsetPx) const {
    outOpacity = 0.0f;
    outYOffsetPx = 0.0f;
    if (!isActive()) return;

    if (elapsedMs_ < FADE_IN_MS) {
        const float t = std::clamp(
                static_cast<float>(elapsedMs_) / static_cast<float>(FADE_IN_MS), 0.0f, 1.0f);
        const float inv = 1.0f - t;
        const float eased = 1.0f - inv * inv * inv;
        outOpacity = std::max(0.02f, eased);
        outYOffsetPx = (1.0f - eased) * 24.0f * dpi;
        return;
    }

    const int64_t fadeOutStart = FADE_IN_MS + holdMs_;
    if (elapsedMs_ < fadeOutStart) {
        outOpacity = 1.0f;
        outYOffsetPx = 0.0f;
        return;
    }

    const float t = std::clamp(
            static_cast<float>(elapsedMs_ - fadeOutStart) / static_cast<float>(FADE_OUT_MS),
            0.0f, 1.0f);
    const float easeIn = t * t;
    outOpacity = std::clamp(1.0f - easeIn, 0.0f, 1.0f);
    outYOffsetPx = easeIn * 20.0f * dpi;
}

bool ToastOverlay::tick(const bool modalBlocking) {
    if (!isActive()) return false;
    const auto now = std::chrono::steady_clock::now();
    const int64_t dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick_).count();
    lastTick_ = now;
    if (modalBlocking || dtMs <= 0) return false;

    const int64_t fadeOutStart = FADE_IN_MS + holdMs_;
    const int64_t totalMs = fadeOutStart + FADE_OUT_MS;
    const int64_t prevElapsed = elapsedMs_;

    if (hovered_) {
        if (elapsedMs_ < FADE_IN_MS) {
            elapsedMs_ = std::min(FADE_IN_MS, elapsedMs_ + dtMs);
            return true;
        }
        if (elapsedMs_ >= fadeOutStart) {
            elapsedMs_ = std::max<int64_t>(FADE_IN_MS, fadeOutStart - 1);
            return true;
        }
        return false;
    }

    elapsedMs_ += dtMs;
    if (elapsedMs_ >= totalMs) {
        dismiss();
        return true;
    }
    const bool wasAnimating = (prevElapsed < FADE_IN_MS) || (prevElapsed >= fadeOutStart);
    const bool nowAnimating = (elapsedMs_ < FADE_IN_MS) || (elapsedMs_ >= fadeOutStart);
    return wasAnimating || nowAnimating;
}

bool ToastOverlay::isVisible(const ExplorerWindow& app) const {
    return isActive() && !app.modalActive;
}

bool ToastOverlay::onMouseButton(
        ExplorerWindow& app, const int button, const int action, const int, const double cx, const double cy) {
    if (!isVisible(app) || !layout_.card.valid()) return false;
    if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_PRESS &&
        layout_.card.contains(static_cast<float>(cx), static_cast<float>(cy))) {
        app.dismissToast();
        return true;
    }
    return false;
}

bool ToastOverlay::onCursorPos(ExplorerWindow& app, const double cx, const double cy) {
    if (isVisible(app) && layout_.card.valid()) {
        const float mx = static_cast<float>(cx);
        const float my = static_cast<float>(cy);
        const bool overCard = layout_.card.contains(mx, my);
        const bool overClose = layout_.closeBtn.contains(mx, my);
        if (overCard != hovered_ || overClose != closeHovered_) {
            hovered_ = overCard;
            closeHovered_ = overClose;
            app.uiDirty = true;
            app.needsRender = true;
        }
        if (overCard) {
            app.windowHost.setCursorShape(app.activeSlot, platform::CursorShape::Hand);
            return true;
        }
    } else if (hovered_ || closeHovered_) {
        hovered_ = false;
        closeHovered_ = false;
    }
    return false;
}

void ToastOverlay::appendMesh(
        ExplorerWindow& app,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!isVisible(app)) {
        layout_ = {};
        return;
    }
    ToastNotification tn;
    tn.tone = tone_;
    tn.title = title_;
    tn.message = message_;
    currentAnim(dpi, tn.opacity, tn.yOffsetPx);
    tn.closeHovered = closeHovered_;
    const float toastAreaLeft = (app.thumbnailMode && app.explorerChromeVisible && app.explorerRegions.gridRect.valid())
            ? app.explorerRegions.gridRect.x0
            : 0.0f;
    const float toastAreaRight = (app.thumbnailMode && app.explorerChromeVisible && app.explorerRegions.gridRect.valid())
            ? app.explorerRegions.gridRect.x1
            : static_cast<float>(uiW);
    const float bottomMarginPx = (app.thumbnailMode && app.explorerChromeVisible && app.explorerRegions.statusBar.valid())
            ? (app.explorerRegions.statusBar.height() + 18.0f * dpi)
            : (22.0f * dpi);
    const ToastLayout localLayout = computeToastLayout(
            uiW, uiH, dpi, toastAreaLeft, toastAreaRight, bottomMarginPx, tn, font);
    appendToastNotificationMesh(uiW, uiH, dpi, localLayout, tn, font, vertices, indices);
    layout_ = localLayout;
    layout_.card.x0 += static_cast<float>(uiOffX);
    layout_.card.y0 += static_cast<float>(uiOffY);
    layout_.card.x1 += static_cast<float>(uiOffX);
    layout_.card.y1 += static_cast<float>(uiOffY);
    layout_.closeBtn.x0 += static_cast<float>(uiOffX);
    layout_.closeBtn.y0 += static_cast<float>(uiOffY);
    layout_.closeBtn.x1 += static_cast<float>(uiOffX);
    layout_.closeBtn.y1 += static_cast<float>(uiOffY);
}

// =============================================================================
// ContextMenuOverlay
// =============================================================================

void ContextMenuOverlay::open(
        UiMenuModel model,
        const float anchorX,
        const float anchorY,
        std::vector<std::filesystem::path> paths,
        std::filesystem::path folderTarget,
        const bool singleIsFolder,
        const bool fromNavOrBreadcrumb) {
    paths_ = std::move(paths);
    folderTarget_ = std::move(folderTarget);
    singleIsFolder_ = singleIsFolder;
    fromNavOrBreadcrumb_ = fromNavOrBreadcrumb;
    menu_.open(std::move(model), anchorX, anchorY);
}

void ContextMenuOverlay::layout(const int uiW, const int uiH, const float dpi, UiFontAtlas& font) {
    menu_.layout(uiW, uiH, dpi, font);
}

bool ContextMenuOverlay::close() {
    const bool wasActive = menu_.isOpen() || hasTargetState();
    menu_.close();
    paths_.clear();
    folderTarget_.clear();
    singleIsFolder_ = false;
    fromNavOrBreadcrumb_ = false;
    return wasActive;
}

bool ContextMenuOverlay::onKey(
        ExplorerWindow& app, const int key, const int, const int action, const int) {
    if (!menu_.isOpen()) return false;
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        UiMenuKey mk = UiMenuKey::None;
        switch (key) {
            case GLFW_KEY_UP: mk = UiMenuKey::Up; break;
            case GLFW_KEY_DOWN: mk = UiMenuKey::Down; break;
            case GLFW_KEY_LEFT: mk = UiMenuKey::Left; break;
            case GLFW_KEY_RIGHT: mk = UiMenuKey::Right; break;
            case GLFW_KEY_ENTER:
            case GLFW_KEY_KP_ENTER: mk = UiMenuKey::Enter; break;
            case GLFW_KEY_ESCAPE: mk = UiMenuKey::Escape; break;
            default: break;
        }
        if (mk != UiMenuKey::None) {
            int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
            app.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
            const UiMenu::ClickResult res = menu_.onKey(
                    mk, uiW, uiH, app.currentDpiScale(), app.uiFontForWindow());
            if (res.invokedActionId != 0) {
                app.executeContextMenuAction(static_cast<ExplorerContextAction>(res.invokedActionId));
            } else if (res.closed) {
                app.closeContextMenu();
            } else if (res.consumed) {
                app.uiDirty = true;
                app.needsRender = true;
            }
        }
    }
    return true;
}

bool ContextMenuOverlay::onMouseButton(
        ExplorerWindow& app, const int button, const int action, const int, const double cx, const double cy) {
    if (!menu_.isOpen()) return false;
    if (button == GLFW_MOUSE_BUTTON_RIGHT) {
        // Let WM_CONTEXTMENU open a fresh menu at the new click location.
        return true;
    }
    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    app.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const UiMenu::ClickResult res = menu_.onMouseButton(
            static_cast<float>(cx - uiOffX),
            static_cast<float>(cy - uiOffY),
            button == GLFW_MOUSE_BUTTON_LEFT,
            action == GLFW_PRESS,
            uiW, uiH, app.currentDpiScale(), app.uiFontForWindow());
    if (res.invokedActionId != 0) {
        app.executeContextMenuAction(static_cast<ExplorerContextAction>(res.invokedActionId));
    } else if (res.closed) {
        app.closeContextMenu();
    } else if (res.consumed) {
        app.uiDirty = true;
        app.needsRender = true;
    }
    return true;
}

bool ContextMenuOverlay::onCursorPos(ExplorerWindow& app, const double cx, const double cy) {
    if (!menu_.isOpen()) return false;
    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    app.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    if (menu_.onMouseMove(
                static_cast<float>(cx - uiOffX),
                static_cast<float>(cy - uiOffY),
                uiW, uiH, app.currentDpiScale(), app.uiFontForWindow())) {
        app.uiDirty = true;
        app.needsRender = true;
    }
    app.windowHost.setCursorShape(app.activeSlot, platform::CursorShape::Arrow);
    return true;
}

bool ContextMenuOverlay::onScroll(ExplorerWindow& app, const double, const double) {
    if (!menu_.isOpen()) return false;
    app.closeContextMenu();
    return true;
}

void ContextMenuOverlay::appendMesh(
        ExplorerWindow& app,
        const int, const int, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!menu_.isOpen() || app.modalActive) return;
    UiMeshBuilder menuMb(uiW, uiH, vertices, indices);
    menu_.renderVulkan(menuMb, font, app.explorerTheme, uiW, uiH, dpi);
}

// =============================================================================
// ModalOverlay
// =============================================================================

bool ModalOverlay::isVisible(const ExplorerWindow& app) const {
    return app.modalActive;
}

bool ModalOverlay::onKey(
        ExplorerWindow& app, const int key, const int, const int action, const int mods) {
    if (!app.modalActive) return false;
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return true;
    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_ESCAPE) {
            if (app.modalState.config.isProgress) {
                if (!app.modalState.progressCanceling) {
                    app.modalState.progressCanceling = true;
                    app.uiDirty = true;
                    app.needsRender = true;
                }
            } else {
                app.modalState.accepted = false;
                app.modalState.finished = true;
            }
            return true;
        }
        if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
            app.tryConfirmActiveModal();
            return true;
        }
        if (key == GLFW_KEY_SPACE && app.modalState.hasCheckbox() && !app.modalState.config.hasInput) {
            app.modalState.toggleCheckbox();
            app.uiDirty = true;
            app.needsRender = true;
            return true;
        }
    }
    if (app.modalState.config.hasInput) {
        GLFWwindow* window = app.activeWindow();
        if (ctrl && key == GLFW_KEY_A) {
            app.modalState.selectAll();
        } else if (ctrl && key == GLFW_KEY_C) {
            if (app.modalState.hasSelection()) {
                platform::copyTextToClipboard(window, app.modalState.selectedText());
            }
        } else if (ctrl && key == GLFW_KEY_X) {
            if (app.modalState.hasSelection()) {
                platform::copyTextToClipboard(window, app.modalState.selectedText());
                app.modalState.deleteSelection();
            }
        } else if (ctrl && key == GLFW_KEY_V) {
            if (const char* clip = glfwGetClipboardString(window); clip != nullptr && *clip != '\0') {
                std::string clean;
                for (const char* p = clip; *p != '\0'; ++p) {
                    if (*p == '\r' || *p == '\n') break;
                    clean.push_back(*p);
                }
                app.modalState.insertUtf8(clean);
            }
        } else if (key == GLFW_KEY_BACKSPACE) {
            app.modalState.backspace();
        } else if (key == GLFW_KEY_DELETE) {
            app.modalState.deleteForward();
        } else if (key == GLFW_KEY_LEFT) {
            app.modalState.moveLeft(shift);
        } else if (key == GLFW_KEY_RIGHT) {
            app.modalState.moveRight(shift);
        } else if (key == GLFW_KEY_HOME) {
            app.modalState.moveHome(shift);
        } else if (key == GLFW_KEY_END) {
            app.modalState.moveEnd(shift);
        }
        app.uiDirty = true;
        app.needsRender = true;
    }
    return true;
}

bool ModalOverlay::onChar(ExplorerWindow& app, const unsigned int codepoint) {
    if (!app.modalActive) return false;
    if (app.modalState.config.hasInput && codepoint >= 32u && codepoint != 127u) {
        const std::string utf8 = encodeUtf8Codepoint(codepoint);
        if (!utf8.empty()) {
            app.modalState.insertUtf8(utf8);
            app.uiDirty = true;
            app.needsRender = true;
        }
    }
    return true;
}

bool ModalOverlay::onMouseButton(
        ExplorerWindow& app, const int button, const int action, const int, const double cx, const double cy) {
    if (!app.modalActive) return false;
    if (button != GLFW_MOUSE_BUTTON_LEFT) return true;
    const ModalHitId hit = hitTestModalDialog(
            app.modalLayout, app.modalState, static_cast<float>(cx), static_cast<float>(cy));
    if (action == GLFW_PRESS) {
        if (hit == ModalHitId::InputBox && app.modalState.config.hasInput) {
            const size_t pos = app.modalState.byteIndexForInputX(
                    app.modalLayout, app.uiFontForWindow(), static_cast<float>(cx));
            app.modalState.clearSelectionTo(pos);
            app.modalState.draggingSelection = true;
        } else if (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton || hit == ModalHitId::Checkbox) {
            app.modalState.pressed = hit;
        }
        app.uiDirty = true;
        app.needsRender = true;
    } else if (action == GLFW_RELEASE) {
        app.modalState.draggingSelection = false;
        const ModalHitId pressed = std::exchange(app.modalState.pressed, ModalHitId::None);
        app.uiDirty = true;
        app.needsRender = true;
        if (pressed == hit) {
            if (hit == ModalHitId::CancelButton) {
                if (app.modalState.config.isProgress) {
                    app.modalState.progressCanceling = true;
                } else {
                    app.modalState.accepted = false;
                    app.modalState.finished = true;
                }
            } else if (hit == ModalHitId::ConfirmButton) {
                app.tryConfirmActiveModal();
            } else if (hit == ModalHitId::Checkbox) {
                app.modalState.toggleCheckbox();
            }
        }
    }
    return true;
}

bool ModalOverlay::onCursorPos(ExplorerWindow& app, const double cx, const double cy) {
    if (!app.modalActive) return false;
    if (app.modalState.draggingSelection && app.modalState.config.hasInput) {
        GLFWwindow* window = app.activeWindow();
        if (window == nullptr || glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
            app.modalState.draggingSelection = false;
        } else {
            app.modalState.caretPos = app.modalState.byteIndexForInputX(
                    app.modalLayout, app.uiFontForWindow(), static_cast<float>(cx));
            app.modalState.resetBlink();
            app.uiDirty = true;
            app.needsRender = true;
            return true;
        }
    }
    const ModalHitId hit = hitTestModalDialog(
            app.modalLayout, app.modalState, static_cast<float>(cx), static_cast<float>(cy));
    if (hit != app.modalState.hovered) {
        app.modalState.hovered = hit;
        app.uiDirty = true;
        app.needsRender = true;
    }
    const platform::CursorShape shape =
            (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton || hit == ModalHitId::Checkbox)
                    ? platform::CursorShape::Hand
                    : platform::CursorShape::Arrow;
    app.windowHost.setCursorShape(app.activeSlot, shape);
    return true;
}

bool ModalOverlay::onScroll(ExplorerWindow& app, const double, const double) {
    return app.modalActive;
}

void ModalOverlay::appendMesh(
        ExplorerWindow& app,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!app.modalActive) {
        app.modalLayout = {};
        return;
    }
    const ModalDialogLayout localModal = computeModalDialogLayout(uiW, uiH, dpi, app.modalState, font);
    appendModalDialogMesh(localModal, app.explorerTheme, app.modalState, font, vertices, indices);
    app.modalLayout = localModal;
    if (uiOffX != 0 || uiOffY != 0) {
        const auto offsetRect = [uiOffX, uiOffY](UiRect& r) {
            if (!r.valid()) return;
            r.x0 += static_cast<float>(uiOffX);
            r.y0 += static_cast<float>(uiOffY);
            r.x1 += static_cast<float>(uiOffX);
            r.y1 += static_cast<float>(uiOffY);
        };
        offsetRect(app.modalLayout.card);
        offsetRect(app.modalLayout.footer);
        offsetRect(app.modalLayout.bannerArea);
        offsetRect(app.modalLayout.contentArea);
        offsetRect(app.modalLayout.inputBox);
        offsetRect(app.modalLayout.progressTrack);
        offsetRect(app.modalLayout.cancelBtn);
        offsetRect(app.modalLayout.confirmBtn);
    }
}

// =============================================================================
// UiOverlayStack
// =============================================================================

bool UiOverlayStack::anyVisible(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->isVisible(app)) return true;
    }
    return false;
}

bool UiOverlayStack::wantsClientHitTest(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->wantsClientHitTest(app)) return true;
    }
    return false;
}

bool UiOverlayStack::blocksCursorAutoHide(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->blocksCursorAutoHide(app)) return true;
    }
    return false;
}

bool UiOverlayStack::blocksHoverPreview(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->blocksHoverPreview(app)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchKey(
        ExplorerWindow& app, const int key, const int scancode, const int action, const int mods) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onKey(app, key, scancode, action, mods)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchChar(ExplorerWindow& app, const unsigned int codepoint) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onChar(app, codepoint)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchMouseButton(
        ExplorerWindow& app, const int button, const int action, const int mods, const double cx, const double cy) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onMouseButton(app, button, action, mods, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchCursorPos(ExplorerWindow& app, const double cx, const double cy) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onCursorPos(app, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchScroll(ExplorerWindow& app, const double xoffset, const double yoffset) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onScroll(app, xoffset, yoffset)) return true;
    }
    return false;
}

void UiOverlayStack::clearLayouts() {
    for (UiOverlay* layer : layers()) {
        layer->clearLayout();
    }
}

void UiOverlayStack::appendMeshes(
        ExplorerWindow& app,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    for (UiOverlay* layer : layers()) {
        layer->appendMesh(app, uiOffX, uiOffY, uiW, uiH, dpi, font, vertices, indices);
    }
}
