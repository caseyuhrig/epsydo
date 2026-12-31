#include "ui/modal_overlay.hpp"
#include "platform/platform.hpp"
#include "ui/modal_dialog.hpp"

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

bool ModalOverlay::isVisible(const IUiWindowHost& host) const {
    return host.isModalActive();
}

bool ModalOverlay::onKey(
        IUiWindowHost& host, const int key, const int, const int action, const int mods) {
    if (!host.isModalActive()) return false;
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return true;
    ModalDialogState& st = host.modalState();
    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_ESCAPE) {
            if (st.config.isProgress) {
                if (!st.progressCanceling) {
                    st.progressCanceling = true;
                    host.markUiDirty();
                }
            } else {
                st.accepted = false;
                st.finished = true;
            }
            return true;
        }
        if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
            if (!st.config.isProgress && !st.config.hasInput &&
                st.focusedButton == ModalHitId::CancelButton) {
                st.accepted = false;
                st.finished = true;
            } else {
                host.tryConfirmActiveModal();
            }
            return true;
        }
        if (st.hasBothButtons() && !st.config.hasInput) {
            if (key == GLFW_KEY_TAB) {
                st.focusedButton = (st.focusedButton == ModalHitId::CancelButton)
                        ? ModalHitId::ConfirmButton
                        : ModalHitId::CancelButton;
                host.markUiDirty();
                return true;
            }
            if (key == GLFW_KEY_LEFT && st.focusedButton != ModalHitId::CancelButton) {
                st.focusedButton = ModalHitId::CancelButton;
                host.markUiDirty();
                return true;
            }
            if (key == GLFW_KEY_RIGHT && st.focusedButton != ModalHitId::ConfirmButton) {
                st.focusedButton = ModalHitId::ConfirmButton;
                host.markUiDirty();
                return true;
            }
        }
        if (key == GLFW_KEY_SPACE && !st.config.hasInput) {
            if (st.hasCheckbox()) {
                st.toggleCheckbox();
                host.markUiDirty();
            } else if (!st.config.isProgress) {
                if (st.focusedButton == ModalHitId::CancelButton) {
                    st.accepted = false;
                    st.finished = true;
                } else {
                    host.tryConfirmActiveModal();
                }
            }
            return true;
        }
    }
    if (st.config.hasInput) {
        GLFWwindow* window = host.uiNativeWindow();
        if (ctrl && key == GLFW_KEY_A) {
            st.selectAll();
        } else if (ctrl && key == GLFW_KEY_C) {
            if (st.hasSelection()) {
                platform::copyTextToClipboard(window, st.selectedText());
            }
        } else if (ctrl && key == GLFW_KEY_X) {
            if (st.hasSelection()) {
                platform::copyTextToClipboard(window, st.selectedText());
                st.deleteSelection();
            }
        } else if (ctrl && key == GLFW_KEY_V) {
            if (const char* clip = glfwGetClipboardString(window); clip != nullptr && *clip != '\0') {
                std::string clean;
                for (const char* p = clip; *p != '\0'; ++p) {
                    if (*p == '\r' || *p == '\n') break;
                    clean.push_back(*p);
                }
                st.insertUtf8(clean);
            }
        } else if (key == GLFW_KEY_BACKSPACE) {
            st.backspace();
        } else if (key == GLFW_KEY_DELETE) {
            st.deleteForward();
        } else if (key == GLFW_KEY_LEFT) {
            st.moveLeft(shift);
        } else if (key == GLFW_KEY_RIGHT) {
            st.moveRight(shift);
        } else if (key == GLFW_KEY_HOME) {
            st.moveHome(shift);
        } else if (key == GLFW_KEY_END) {
            st.moveEnd(shift);
        }
        host.markUiDirty();
    }
    return true;
}

bool ModalOverlay::onChar(IUiWindowHost& host, const unsigned int codepoint) {
    if (!host.isModalActive()) return false;
    ModalDialogState& st = host.modalState();
    if (st.config.hasInput && codepoint >= 32u && codepoint != 127u) {
        const std::string utf8 = encodeUtf8Codepoint(codepoint);
        if (!utf8.empty()) {
            st.insertUtf8(utf8);
            host.markUiDirty();
        }
    }
    return true;
}

bool ModalOverlay::onMouseButton(
        IUiWindowHost& host, const int button, const int action, const int, const double cx, const double cy) {
    if (!host.isModalActive()) return false;
    if (button != GLFW_MOUSE_BUTTON_LEFT) return true;
    ModalDialogState& st = host.modalState();
    const ModalDialogLayout& layout = host.modalLayout();
    const ModalHitId hit = hitTestModalDialog(
            layout, st, static_cast<float>(cx), static_cast<float>(cy));
    if (action == GLFW_PRESS) {
        if (hit == ModalHitId::InputBox && st.config.hasInput) {
            const size_t pos = st.byteIndexForInputX(
                    layout, host.uiFontAtlas(), static_cast<float>(cx));
            st.clearSelectionTo(pos);
            st.draggingSelection = true;
        } else if (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton || hit == ModalHitId::Checkbox) {
            st.pressed = hit;
        }
        host.markUiDirty();
    } else if (action == GLFW_RELEASE) {
        st.draggingSelection = false;
        const ModalHitId pressed = std::exchange(st.pressed, ModalHitId::None);
        host.markUiDirty();
        if (pressed == hit) {
            if (hit == ModalHitId::CancelButton) {
                if (st.config.isProgress) {
                    st.progressCanceling = true;
                } else {
                    st.accepted = false;
                    st.finished = true;
                }
            } else if (hit == ModalHitId::ConfirmButton) {
                host.tryConfirmActiveModal();
            } else if (hit == ModalHitId::Checkbox) {
                st.toggleCheckbox();
            }
        }
    }
    return true;
}

bool ModalOverlay::onCursorPos(IUiWindowHost& host, const double cx, const double cy) {
    if (!host.isModalActive()) return false;
    ModalDialogState& st = host.modalState();
    const ModalDialogLayout& layout = host.modalLayout();
    if (st.draggingSelection && st.config.hasInput) {
        GLFWwindow* window = host.uiNativeWindow();
        if (window == nullptr || glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
            st.draggingSelection = false;
        } else {
            st.caretPos = st.byteIndexForInputX(
                    layout, host.uiFontAtlas(), static_cast<float>(cx));
            st.resetBlink();
            host.markUiDirty();
            return true;
        }
    }
    const ModalHitId hit = hitTestModalDialog(
            layout, st, static_cast<float>(cx), static_cast<float>(cy));
    if (hit != st.hovered) {
        st.hovered = hit;
        host.markUiDirty();
    }
    const platform::CursorShape shape =
            (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton || hit == ModalHitId::Checkbox)
                    ? platform::CursorShape::Hand
                    : platform::CursorShape::Arrow;
    host.setUiCursorShape(shape);
    return true;
}

bool ModalOverlay::onScroll(IUiWindowHost& host, const double, const double) {
    return host.isModalActive();
}

void ModalOverlay::appendMesh(
        IUiWindowHost& host,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!host.isModalActive()) {
        host.clearModalLayout();
        return;
    }
    const ModalDialogState& st = host.modalState();
    ModalDialogLayout& layout = host.modalLayout();
    const ModalDialogLayout localModal = computeModalDialogLayout(uiW, uiH, dpi, st, font);
    appendModalDialogMesh(localModal, host.uiTheme(), st, font, vertices, indices);
    layout = localModal;
    if (uiOffX != 0 || uiOffY != 0) {
        const auto offsetRect = [uiOffX, uiOffY](UiRect& r) {
            if (!r.valid()) return;
            r.x0 += static_cast<float>(uiOffX);
            r.y0 += static_cast<float>(uiOffY);
            r.x1 += static_cast<float>(uiOffX);
            r.y1 += static_cast<float>(uiOffY);
        };
        offsetRect(layout.card);
        offsetRect(layout.footer);
        offsetRect(layout.bannerArea);
        offsetRect(layout.contentArea);
        offsetRect(layout.inputBox);
        offsetRect(layout.progressTrack);
        offsetRect(layout.checkboxRow);
        offsetRect(layout.cancelBtn);
        offsetRect(layout.confirmBtn);
    }
}
