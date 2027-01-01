#include "ui/ui_text_input.hpp"
#include "platform/platform.hpp"
#include "ui/ui_input_types.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>

size_t prevUtf8Char(const std::string& s, size_t idx) {
    if (idx == 0) return 0;
    idx = std::min(idx, s.size());
    do {
        idx--;
    } while (idx > 0 && (static_cast<unsigned char>(s[idx]) & 0xC0u) == 0x80u);
    return idx;
}

size_t nextUtf8Char(const std::string& s, size_t idx) {
    if (idx >= s.size()) return s.size();
    do {
        idx++;
    } while (idx < s.size() && (static_cast<unsigned char>(s[idx]) & 0xC0u) == 0x80u);
    return idx;
}

std::string encodeUtf8Codepoint(const uint32_t codepoint) {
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

std::string UiTextInput::selectedText() const {
    const size_t a = std::min(selMin(), text.size());
    const size_t b = std::min(selMax(), text.size());
    if (b <= a) return {};
    return text.substr(a, b - a);
}

void UiTextInput::selectAll() {
    selAnchorByte = 0;
    caretByte = text.size();
}

void UiTextInput::clearSelectionTo(const size_t bytePos) {
    caretByte = std::min(bytePos, text.size());
    selAnchorByte = caretByte;
}

bool UiTextInput::deleteSelection() {
    const size_t a = std::min(selMin(), text.size());
    const size_t b = std::min(selMax(), text.size());
    if (b <= a) {
        caretByte = a;
        selAnchorByte = a;
        return false;
    }
    text.erase(a, b - a);
    caretByte = a;
    selAnchorByte = a;
    return true;
}

bool UiTextInput::insertUtf8(const std::string& utf8) {
    if (utf8.empty()) return false;
    if (hasSelection()) deleteSelection();
    caretByte = std::min(caretByte, text.size());
    text.insert(caretByte, utf8);
    caretByte += utf8.size();
    selAnchorByte = caretByte;
    return true;
}

bool UiTextInput::backspace() {
    if (hasSelection()) {
        return deleteSelection();
    }
    caretByte = std::min(caretByte, text.size());
    if (caretByte == 0) return false;
    const size_t prev = prevUtf8Char(text, caretByte);
    text.erase(prev, caretByte - prev);
    caretByte = prev;
    selAnchorByte = prev;
    return true;
}

bool UiTextInput::deleteForward() {
    if (hasSelection()) {
        return deleteSelection();
    }
    caretByte = std::min(caretByte, text.size());
    if (caretByte >= text.size()) return false;
    const size_t next = nextUtf8Char(text, caretByte);
    text.erase(caretByte, next - caretByte);
    selAnchorByte = caretByte;
    return true;
}

void UiTextInput::moveCaretLeft(const bool shift) {
    if (!shift && hasSelection()) {
        clearSelectionTo(selMin());
        return;
    }
    caretByte = prevUtf8Char(text, caretByte);
    if (!shift) selAnchorByte = caretByte;
}

void UiTextInput::moveCaretRight(const bool shift) {
    if (!shift && hasSelection()) {
        clearSelectionTo(selMax());
        return;
    }
    caretByte = nextUtf8Char(text, caretByte);
    if (!shift) selAnchorByte = caretByte;
}

void UiTextInput::moveCaretHome(const bool shift) {
    caretByte = 0;
    if (!shift) selAnchorByte = 0;
}

void UiTextInput::moveCaretEnd(const bool shift) {
    caretByte = text.size();
    if (!shift) selAnchorByte = caretByte;
}

bool UiTextInput::handleStandardKey(
        const int key, const int mods, GLFWwindow* clipboardWindow, bool& outTextChanged) {
    outTextChanged = false;
    const bool shift = (mods & ui_input::kModShift) != 0;
    const bool ctrlOnly = (mods & ui_input::kModControl) != 0 &&
            (mods & (ui_input::kModAlt | ui_input::kModSuper)) == 0;

    if (ctrlOnly && key == ui_input::kKeyA) {
        selectAll();
        return true;
    }
    if (ctrlOnly && key == ui_input::kKeyC) {
        if (hasSelection()) {
            platform::copyTextToClipboard(clipboardWindow, selectedText());
        }
        return true;
    }
    if (ctrlOnly && key == ui_input::kKeyX) {
        if (hasSelection()) {
            platform::copyTextToClipboard(clipboardWindow, selectedText());
            outTextChanged = deleteSelection();
        }
        return true;
    }
    if (ctrlOnly && key == ui_input::kKeyV) {
        if (clipboardWindow != nullptr) {
            if (const char* clip = glfwGetClipboardString(clipboardWindow); clip != nullptr && *clip != '\0') {
                std::string clean;
                for (const char* p = clip; *p != '\0'; ++p) {
                    if (*p == '\r' || *p == '\n') break;
                    clean.push_back(*p);
                }
                outTextChanged = insertUtf8(clean);
            }
        }
        return true;
    }
    if (key == ui_input::kKeyBackspace) {
        outTextChanged = backspace();
        return true;
    }
    if (key == ui_input::kKeyDelete) {
        outTextChanged = deleteForward();
        return true;
    }
    if (key == ui_input::kKeyLeft) {
        moveCaretLeft(shift);
        return true;
    }
    if (key == ui_input::kKeyRight) {
        moveCaretRight(shift);
        return true;
    }
    if (key == ui_input::kKeyHome) {
        moveCaretHome(shift);
        return true;
    }
    if (key == ui_input::kKeyEnd) {
        moveCaretEnd(shift);
        return true;
    }
    return false;
}

float UiTextInput::computeScrollX(
        UiFontAtlas& font, const UiFontSize fontSize,
        const float contentWidthPx, const float caretMarginPx) const {
    if (contentWidthPx <= 0.0f || text.empty()) return 0.0f;
    const size_t clampedCaret = std::min(caretByte, text.size());
    const float caretX = font.measureWidth(text.substr(0, clampedCaret), fontSize);
    const float maxVisibleX = std::max(0.0f, contentWidthPx - caretMarginPx);
    return (caretX > maxVisibleX) ? (caretX - maxVisibleX) : 0.0f;
}

size_t UiTextInput::byteIndexForX(
        UiFontAtlas& font, const UiFontSize fontSize,
        const float textStartX, const float contentWidthPx,
        const float caretMarginPx, const float clientX) const {
    const float scrollX = computeScrollX(font, fontSize, contentWidthPx, caretMarginPx);
    const float relX = clientX - textStartX + scrollX;
    if (relX <= 0.0f || text.empty()) return 0;

    size_t bestIdx = 0;
    float bestDist = relX;
    size_t idx = 0;
    while (idx < text.size()) {
        const size_t next = nextUtf8Char(text, idx);
        const float w = font.measureWidth(text.substr(0, next), fontSize);
        const float dist = std::abs(w - relX);
        if (dist < bestDist) {
            bestDist = dist;
            bestIdx = next;
        }
        idx = next;
    }
    return bestIdx;
}
