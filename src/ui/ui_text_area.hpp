#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_scrollbar.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class UiTextArea;

class TextAreaLayout final : public ExplicitLayout {
public:
    explicit TextAreaLayout(UiTextArea& area) : area_(area) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiTextArea& area_;
};

// Reusable multi-line, word-wrapped text area control with mouse click/drag/double-click
// selection, blinking caret, keyboard navigation, clipboard Cut/Copy/Paste, Undo/Redo stack,
// optional syntax-lite key/heading styling, and owned vertical UiScrollbar.
class UiTextArea : public UiControl {
public:
    UiTextArea();
    ~UiTextArea() override = default;

    bool readOnly = false;
    bool highlightMetadataSyntax = false;  // Highlights [headings]/=== lines and "Key: Value" labels

    UiScrollbar* scrollbar = nullptr;
    UiRect textRect;

    std::function<void()> onTextChanged;
    std::function<void(const std::string& copiedText)> onCopied;

    const std::string& text() const { return text_; }
    void setText(const std::string& utf8, bool resetUndo = true);

    bool hasSelection() const { return caretByte_ != selAnchorByte_; }
    size_t selMin() const { return std::min(caretByte_, selAnchorByte_); }
    size_t selMax() const { return std::max(caretByte_, selAnchorByte_); }
    std::string selectedText() const;

    bool canUndo() const { return !undoStack_.empty() && !readOnly; }
    bool canRedo() const { return !redoStack_.empty() && !readOnly; }

    void selectAll();
    void clearSelectionTo(size_t bytePos);
    bool copySelection(bool fallbackAll = false);
    bool cutSelection();
    bool pasteClipboard();
    bool undo();
    bool redo();

    bool isCaretVisibleNow() const;
    bool isDragSelecting() const { return dragSelecting_; }
    void ensureWrapUpToDate(UiFontAtlas& font, float dpiScale);
    void syncScrollbar(float dpiScale);

    platform::CursorShape cursorShape() const override { return platform::CursorShape::IBeam; }
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    bool onScroll(float dx, float dy) override;
    bool onKey(int key, int scancode, int action, int mods) override;
    bool onChar(uint32_t codepoint) override;
    void onFocusGained() override;
    void onFocusLost() override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    friend class TextAreaLayout;

    struct VisualLine {
        size_t startByte = 0;  // Inclusive byte offset in text_
        size_t endByte = 0;    // Exclusive byte offset in text_ (excludes trailing '\n')
        bool isHeading = false;
        size_t colonByte = std::string::npos;  // Relative to startByte
    };

    struct Snapshot {
        std::string text;
        size_t caretByte = 0;
        size_t selAnchorByte = 0;
    };

    void resetBlink();
    void pushUndoSnapshot();
    bool deleteSelectionInternal();
    bool insertUtf8Internal(const std::string& utf8, bool recordUndo = true);
    void rebuildWrap(UiFontAtlas& font, float dpiScale);
    size_t findLineForByte(size_t bytePos) const;
    size_t pointToByte(UiFontAtlas& font, float px, float py) const;
    float xForByteOnLine(UiFontAtlas& font, size_t lineIdx, size_t bytePos) const;
    void ensureCaretVisible();
    void moveCaretHorizontal(int dir, bool shift);
    void moveCaretVertical(int deltaLines, bool shift);
    void selectWordAt(size_t bytePos);
    void selectLineAt(size_t bytePos);

    std::string text_;
    size_t caretByte_ = 0;
    size_t selAnchorByte_ = 0;
    double scrollY_ = 0.0;
    double maxScrollY_ = 0.0;
    float lineStepPx_ = 20.0f;
    float cachedWrapW_ = -1.0f;
    float cachedWrapDpi_ = -1.0f;
    bool wrapDirty_ = true;
    float preferredCaretX_ = -1.0f;

    bool dragSelecting_ = false;
    int clickStreak_ = 0;
    size_t lastClickByte_ = 0;
    std::chrono::steady_clock::time_point lastClickTime_{};
    std::chrono::steady_clock::time_point caretEpoch_{};

    std::vector<VisualLine> lines_;
    std::vector<Snapshot> undoStack_;
    std::vector<Snapshot> redoStack_;
};
