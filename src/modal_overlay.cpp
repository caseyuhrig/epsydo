#include "modal_overlay.hpp"
#include "explorer_window.hpp"
#include "modal_dialog.hpp"

#include <GLFW/glfw3.h>

#include <string>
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
            if (!app.modalState.config.isProgress && !app.modalState.config.hasInput &&
                app.modalState.focusedButton == ModalHitId::CancelButton) {
                app.modalState.accepted = false;
                app.modalState.finished = true;
            } else {
                app.tryConfirmActiveModal();
            }
            return true;
        }
        if (app.modalState.hasBothButtons() && !app.modalState.config.hasInput) {
            if (key == GLFW_KEY_TAB) {
                app.modalState.focusedButton = (app.modalState.focusedButton == ModalHitId::CancelButton)
                        ? ModalHitId::ConfirmButton
                        : ModalHitId::CancelButton;
                app.uiDirty = true;
                app.needsRender = true;
                return true;
            }
            if (key == GLFW_KEY_LEFT && app.modalState.focusedButton != ModalHitId::CancelButton) {
                app.modalState.focusedButton = ModalHitId::CancelButton;
                app.uiDirty = true;
                app.needsRender = true;
                return true;
            }
            if (key == GLFW_KEY_RIGHT && app.modalState.focusedButton != ModalHitId::ConfirmButton) {
                app.modalState.focusedButton = ModalHitId::ConfirmButton;
                app.uiDirty = true;
                app.needsRender = true;
                return true;
            }
        }
        if (key == GLFW_KEY_SPACE && !app.modalState.config.hasInput) {
            if (app.modalState.hasCheckbox()) {
                app.modalState.toggleCheckbox();
                app.uiDirty = true;
                app.needsRender = true;
            } else if (!app.modalState.config.isProgress) {
                if (app.modalState.focusedButton == ModalHitId::CancelButton) {
                    app.modalState.accepted = false;
                    app.modalState.finished = true;
                } else {
                    app.tryConfirmActiveModal();
                }
            }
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
