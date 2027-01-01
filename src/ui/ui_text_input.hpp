#pragma once

#include "ui/ui_font.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

struct GLFWwindow;

// Steps backward/forward by one UTF-8 codepoint boundary in s, and encodes a Unicode codepoint to UTF-8.
size_t prevUtf8Char(const std::string& s, size_t idx);
size_t nextUtf8Char(const std::string& s, size_t idx);
std::string encodeUtf8Codepoint(uint32_t codepoint);

// Reusable single-line UTF-8 text input state (caret, selection, editing, horizontal scroll, hit-testing).
struct UiTextInput {
    std::string text;
    size_t caretByte = 0;       // Byte index in text (UTF-8 boundary)
    size_t selAnchorByte = 0;   // Byte index of selection anchor

    bool hasSelection() const { return selAnchorByte != caretByte; }
    size_t selMin() const { return selAnchorByte < caretByte ? selAnchorByte : caretByte; }
    size_t selMax() const { return selAnchorByte > caretByte ? selAnchorByte : caretByte; }
    std::string selectedText() const;

    void selectAll();
    void clearSelectionTo(size_t bytePos);
    bool deleteSelection();
    bool insertUtf8(const std::string& utf8);
    bool backspace();
    bool deleteForward();
    void moveCaretLeft(bool shift);
    void moveCaretRight(bool shift);
    void moveCaretHome(bool shift);
    void moveCaretEnd(bool shift);

    // Handles standard single-line editing & navigation keys (Ctrl+A/C/X/V, Backspace, Delete,
    // Left, Right, Home, End). Returns true if the key was handled; sets outTextChanged if text changed.
    bool handleStandardKey(int key, int mods, GLFWwindow* clipboardWindow, bool& outTextChanged);

    // Computes horizontal scroll offset so the caret stays visible within contentWidthPx.
    float computeScrollX(
            UiFontAtlas& font, UiFontSize fontSize,
            float contentWidthPx, float caretMarginPx) const;

    // Maps an X pixel coordinate relative to textStartX to the nearest UTF-8 byte boundary.
    size_t byteIndexForX(
            UiFontAtlas& font, UiFontSize fontSize,
            float textStartX, float contentWidthPx,
            float caretMarginPx, float clientX) const;
};
