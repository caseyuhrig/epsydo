#include "ui/ui_text_area.hpp"
#include "ui/ui_window_host.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <utility>

namespace {

constexpr size_t kMaxUndoSnapshots = 100;

size_t prevUtf8Pos(const std::string& s, size_t pos) {
    if (pos == 0) return 0;
    pos = std::min(pos, s.size());
    pos--;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
        pos--;
    }
    return pos;
}

size_t nextUtf8Pos(const std::string& s, size_t pos) {
    if (pos >= s.size()) return s.size();
    pos++;
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
        pos++;
    }
    return pos;
}

std::string normalizeNewlines(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    for (size_t i = 0; i < src.size(); i++) {
        if (src[i] == '\r') {
            out.push_back('\n');
            if (i + 1 < src.size() && src[i + 1] == '\n') i++;
        } else {
            out.push_back(src[i]);
        }
    }
    return out;
}

std::string encodeUtf8(const uint32_t cp) {
    std::string utf8;
    if (cp < 0x80u) {
        utf8.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        utf8.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        utf8.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        utf8.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        utf8.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        utf8.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        utf8.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    return utf8;
}

bool isWordChar(const char ch) {
    const unsigned char u = static_cast<unsigned char>(ch);
    return std::isalnum(u) != 0 || ch == '_';
}

}  // namespace

void TextAreaLayout::computeExplicit(const LayoutContext& ctx) {
    area_.textRect = {};
    if (area_.scrollbar != nullptr) area_.scrollbar->clear();
    if (!ctx.bounds.valid()) return;

    const float dpi = ctx.dpiScale;
    const float padX = dip(16.0f, dpi);
    const float padY = dip(12.0f, dpi);
    const float sbReserve = dip(18.0f, dpi);
    area_.textRect = {
        ctx.bounds.x0 + padX,
        ctx.bounds.y0 + padY,
        std::max(ctx.bounds.x0 + padX + 40.0f, ctx.bounds.x1 - sbReserve - dip(6.0f, dpi)),
        std::max(ctx.bounds.y0 + padY + 20.0f, ctx.bounds.y1 - padY),
    };
    if (ctx.font != nullptr) {
        area_.ensureWrapUpToDate(*ctx.font, dpi);
    }
    area_.syncScrollbar(dpi);
}

UiTextArea::UiTextArea() {
    setFocusable(true);
    caretEpoch_ = std::chrono::steady_clock::now();
    scrollbar = emplaceChild<UiScrollbar>();
    scrollbar->arrowStepProvider = [this]() {
        return static_cast<double>(lineStepPx_) * 3.0;
    };
    scrollbar->onScrollChanged = [this](const double nextY) {
        const double clamped = std::clamp(nextY, 0.0, maxScrollY_);
        if (std::abs(clamped - scrollY_) > 0.1) {
            scrollY_ = clamped;
            if (windowHost() != nullptr) {
                syncScrollbar(windowHost()->uiDpiScale());
            }
            markDirty();
        }
    };
    setLayoutManager(std::make_unique<TextAreaLayout>(*this));
}

void UiTextArea::setText(const std::string& utf8, const bool resetUndo) {
    text_ = normalizeNewlines(utf8);
    caretByte_ = 0;
    selAnchorByte_ = 0;
    scrollY_ = 0.0;
    preferredCaretX_ = -1.0f;
    wrapDirty_ = true;
    if (resetUndo) {
        undoStack_.clear();
        redoStack_.clear();
    }
    resetBlink();
    markDirty();
}

std::string UiTextArea::selectedText() const {
    if (!hasSelection()) return {};
    const size_t a = selMin();
    const size_t b = selMax();
    if (a >= text_.size() || b <= a) return {};
    return text_.substr(a, std::min(b, text_.size()) - a);
}

void UiTextArea::selectAll() {
    selAnchorByte_ = 0;
    caretByte_ = text_.size();
    preferredCaretX_ = -1.0f;
    resetBlink();
    markDirty();
}

void UiTextArea::clearSelectionTo(const size_t bytePos) {
    const size_t clamped = std::min(bytePos, text_.size());
    caretByte_ = clamped;
    selAnchorByte_ = clamped;
    preferredCaretX_ = -1.0f;
    resetBlink();
    markDirty();
}

bool UiTextArea::copySelection(const bool fallbackAll) {
    std::string toCopy = hasSelection() ? selectedText() : (fallbackAll ? text_ : std::string{});
    if (toCopy.empty()) return false;
    GLFWwindow* nativeWin = (windowHost() != nullptr) ? windowHost()->uiNativeWindow() : nullptr;
    if (!platform::copyTextToClipboard(nativeWin, toCopy)) return false;
    if (onCopied) onCopied(toCopy);
    return true;
}

bool UiTextArea::cutSelection() {
    if (readOnly || !hasSelection()) return false;
    if (!copySelection(/*fallbackAll=*/false)) return false;
    pushUndoSnapshot();
    deleteSelectionInternal();
    wrapDirty_ = true;
    resetBlink();
    if (onTextChanged) onTextChanged();
    markDirty();
    return true;
}

bool UiTextArea::pasteClipboard() {
    if (readOnly) return false;
    GLFWwindow* nativeWin = (windowHost() != nullptr) ? windowHost()->uiNativeWindow() : nullptr;
    if (nativeWin == nullptr) return false;
    const char* clip = glfwGetClipboardString(nativeWin);
    if (clip == nullptr || *clip == '\0') return false;
    return insertUtf8Internal(normalizeNewlines(clip), /*recordUndo=*/true);
}

bool UiTextArea::undo() {
    if (!canUndo()) return false;
    redoStack_.push_back({text_, caretByte_, selAnchorByte_});
    if (redoStack_.size() > kMaxUndoSnapshots) {
        redoStack_.erase(redoStack_.begin());
    }
    Snapshot prev = std::move(undoStack_.back());
    undoStack_.pop_back();
    text_ = std::move(prev.text);
    caretByte_ = std::min(prev.caretByte, text_.size());
    selAnchorByte_ = std::min(prev.selAnchorByte, text_.size());
    preferredCaretX_ = -1.0f;
    wrapDirty_ = true;
    resetBlink();
    if (onTextChanged) onTextChanged();
    markDirty();
    return true;
}

bool UiTextArea::redo() {
    if (!canRedo()) return false;
    undoStack_.push_back({text_, caretByte_, selAnchorByte_});
    if (undoStack_.size() > kMaxUndoSnapshots) {
        undoStack_.erase(undoStack_.begin());
    }
    Snapshot next = std::move(redoStack_.back());
    redoStack_.pop_back();
    text_ = std::move(next.text);
    caretByte_ = std::min(next.caretByte, text_.size());
    selAnchorByte_ = std::min(next.selAnchorByte, text_.size());
    preferredCaretX_ = -1.0f;
    wrapDirty_ = true;
    resetBlink();
    if (onTextChanged) onTextChanged();
    markDirty();
    return true;
}

bool UiTextArea::isCaretVisibleNow() const {
    if (!focused() || readOnly) return false;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - caretEpoch_).count();
    return ((ms / 530) % 2) == 0;
}

void UiTextArea::resetBlink() {
    caretEpoch_ = std::chrono::steady_clock::now();
}

void UiTextArea::pushUndoSnapshot() {
    undoStack_.push_back({text_, caretByte_, selAnchorByte_});
    if (undoStack_.size() > kMaxUndoSnapshots) {
        undoStack_.erase(undoStack_.begin());
    }
    redoStack_.clear();
}

bool UiTextArea::deleteSelectionInternal() {
    if (!hasSelection()) return false;
    const size_t a = selMin();
    const size_t b = selMax();
    text_.erase(a, b - a);
    caretByte_ = a;
    selAnchorByte_ = a;
    preferredCaretX_ = -1.0f;
    return true;
}

bool UiTextArea::insertUtf8Internal(const std::string& utf8, const bool recordUndo) {
    if (readOnly || utf8.empty()) return false;
    if (recordUndo) pushUndoSnapshot();
    deleteSelectionInternal();
    text_.insert(caretByte_, utf8);
    caretByte_ += utf8.size();
    selAnchorByte_ = caretByte_;
    preferredCaretX_ = -1.0f;
    wrapDirty_ = true;
    resetBlink();
    if (windowHost() != nullptr) {
        ensureWrapUpToDate(windowHost()->uiFontAtlas(), windowHost()->uiDpiScale());
        ensureCaretVisible();
    }
    if (onTextChanged) onTextChanged();
    markDirty();
    return true;
}

void UiTextArea::ensureWrapUpToDate(UiFontAtlas& font, const float dpiScale) {
    const float dpi = std::clamp(dpiScale, 1.0f, 3.0f);
    lineStepPx_ = std::max(dip(18.0f, dpi), std::ceil(font.lineHeight(UiFontSize::Regular) + dip(3.0f, dpi)));
    const float w = textRect.valid() ? textRect.width() : 0.0f;
    if (wrapDirty_ || std::abs(cachedWrapW_ - w) > 2.0f || std::abs(cachedWrapDpi_ - dpi) > 0.01f) {
        rebuildWrap(font, dpi);
    }
}

void UiTextArea::syncScrollbar(const float dpiScale) {
    const double totalH = static_cast<double>(std::max<size_t>(1, lines_.size())) * static_cast<double>(lineStepPx_);
    const double viewH = static_cast<double>(std::max(1.0f, textRect.height()));
    maxScrollY_ = std::max(0.0, totalH - viewH);
    scrollY_ = std::clamp(scrollY_, 0.0, maxScrollY_);
    if (scrollbar != nullptr && bounds().valid()) {
        scrollbar->compute(bounds(), dpiScale, scrollY_, maxScrollY_, viewH);
    }
}

void UiTextArea::rebuildWrap(UiFontAtlas& font, const float dpiScale) {
    lines_.clear();
    cachedWrapW_ = textRect.valid() ? textRect.width() : 0.0f;
    cachedWrapDpi_ = dpiScale;
    wrapDirty_ = false;

    const float maxW = std::max(80.0f, cachedWrapW_);
    if (text_.empty()) {
        lines_.push_back({0, 0, false, std::string::npos});
        syncScrollbar(dpiScale);
        return;
    }

    size_t pos = 0;
    while (pos <= text_.size()) {
        size_t nl = text_.find('\n', pos);
        const bool hasNl = (nl != std::string::npos);
        const size_t lineEnd = hasNl ? nl : text_.size();
        const size_t lineLen = lineEnd - pos;

        const std::string logical = text_.substr(pos, lineLen);
        const bool isHeading = highlightMetadataSyntax &&
                (logical.starts_with("===") || logical.starts_with("---") ||
                 (!logical.empty() && logical.front() == '[' && logical.back() == ']'));
        const UiFontSize fsz = isHeading ? UiFontSize::RegularBold : UiFontSize::Regular;

        if (lineLen == 0 || font.measureWidth(logical, fsz) <= maxW) {
            const size_t colon = (highlightMetadataSyntax && !isHeading) ? logical.find(": ") : std::string::npos;
            lines_.push_back({pos, lineEnd, isHeading, colon});
        } else {
            size_t subStart = pos;
            bool firstSub = true;
            while (subStart < lineEnd) {
                const std::string rest = text_.substr(subStart, lineEnd - subStart);
                if (font.measureWidth(rest, fsz) <= maxW) {
                    const size_t colon = (highlightMetadataSyntax && firstSub && !isHeading)
                            ? rest.find(": ") : std::string::npos;
                    lines_.push_back({subStart, lineEnd, isHeading && firstSub, colon});
                    break;
                }
                // Binary search longest UTF-8 prefix that fits maxW.
                size_t lo = 1;
                size_t hi = rest.size();
                size_t fit = nextUtf8Pos(rest, 0);
                while (lo <= hi) {
                    size_t mid = lo + (hi - lo) / 2;
                    while (mid < rest.size() && (static_cast<unsigned char>(rest[mid]) & 0xC0u) == 0x80u) mid++;
                    if (mid > hi) mid = hi;
                    if (mid == 0) break;
                    if (font.measureWidth(rest.substr(0, mid), fsz) <= maxW) {
                        fit = mid;
                        if (mid == hi) break;
                        lo = mid + 1;
                    } else {
                        if (mid <= 1) break;
                        hi = prevUtf8Pos(rest, mid);
                        if (hi < lo) break;
                    }
                }
                fit = std::max(fit, nextUtf8Pos(rest, 0));
                size_t cut = fit;
                if (cut < rest.size()) {
                    const size_t sp = rest.rfind(' ', cut);
                    if (sp != std::string::npos && sp > 0) {
                        cut = sp + 1;  // Keep trailing space on wrapped line so byte offsets stay contiguous!
                    }
                }
                const size_t subEnd = std::min(lineEnd, subStart + cut);
                const size_t colon = (highlightMetadataSyntax && firstSub && !isHeading)
                        ? rest.substr(0, subEnd - subStart).find(": ")
                        : std::string::npos;
                lines_.push_back({subStart, subEnd, isHeading && firstSub, colon});
                subStart = subEnd;
                firstSub = false;
            }
        }

        if (!hasNl) break;
        pos = nl + 1;
        if (pos == text_.size()) {
            lines_.push_back({pos, pos, false, std::string::npos});
            break;
        }
    }
    syncScrollbar(dpiScale);
}

size_t UiTextArea::findLineForByte(const size_t bytePos) const {
    if (lines_.empty()) return 0;
    for (size_t i = 0; i < lines_.size(); i++) {
        const VisualLine& vl = lines_[i];
        if (bytePos >= vl.startByte && bytePos <= vl.endByte) {
            // If bytePos sits on a soft-wrap boundary shared with next line's startByte, prefer the next line.
            if (bytePos == vl.endByte && i + 1 < lines_.size() && lines_[i + 1].startByte == bytePos) {
                return i + 1;
            }
            return i;
        }
    }
    return lines_.size() - 1;
}

float UiTextArea::xForByteOnLine(UiFontAtlas& font, const size_t lineIdx, const size_t bytePos) const {
    if (lineIdx >= lines_.size()) return textRect.x0;
    const VisualLine& vl = lines_[lineIdx];
    const size_t clamped = std::clamp(bytePos, vl.startByte, vl.endByte);
    const UiFontSize fsz = vl.isHeading ? UiFontSize::RegularBold : UiFontSize::Regular;
    if (clamped <= vl.startByte) return textRect.x0;
    return textRect.x0 + font.measureWidth(text_.substr(vl.startByte, clamped - vl.startByte), fsz);
}

size_t UiTextArea::pointToByte(UiFontAtlas& font, const float px, const float py) const {
    if (lines_.empty() || !textRect.valid()) return 0;
    const double relY = static_cast<double>(py - textRect.y0) + scrollY_;
    const int rawLine = static_cast<int>(std::floor(relY / std::max(1.0f, lineStepPx_)));
    const size_t lineIdx = static_cast<size_t>(std::clamp(rawLine, 0, static_cast<int>(lines_.size()) - 1));
    const VisualLine& vl = lines_[lineIdx];
    const UiFontSize fsz = vl.isHeading ? UiFontSize::RegularBold : UiFontSize::Regular;
    const float localX = px - textRect.x0;
    if (localX <= 0.0f || vl.endByte <= vl.startByte) return vl.startByte;

    const std::string sub = text_.substr(vl.startByte, vl.endByte - vl.startByte);
    float prevW = 0.0f;
    size_t prevPos = 0;
    size_t cur = 0;
    while (cur < sub.size()) {
        const size_t next = nextUtf8Pos(sub, cur);
        const float nextW = font.measureWidth(sub.substr(0, next), fsz);
        if (localX < (prevW + nextW) * 0.5f) {
            return vl.startByte + prevPos;
        }
        prevW = nextW;
        prevPos = next;
        cur = next;
    }
    return vl.endByte;
}

void UiTextArea::ensureCaretVisible() {
    if (!textRect.valid() || lines_.empty()) return;
    const size_t lineIdx = findLineForByte(caretByte_);
    const double lineTop = static_cast<double>(lineIdx) * static_cast<double>(lineStepPx_);
    const double lineBot = lineTop + static_cast<double>(lineStepPx_);
    const double viewH = static_cast<double>(textRect.height());
    if (lineTop < scrollY_) {
        scrollY_ = lineTop;
    } else if (lineBot > scrollY_ + viewH) {
        scrollY_ = lineBot - viewH;
    }
    scrollY_ = std::clamp(scrollY_, 0.0, maxScrollY_);
    if (windowHost() != nullptr) {
        syncScrollbar(windowHost()->uiDpiScale());
    }
}

void UiTextArea::moveCaretHorizontal(const int dir, const bool shift) {
    if (!shift && hasSelection()) {
        caretByte_ = (dir < 0) ? selMin() : selMax();
        selAnchorByte_ = caretByte_;
    } else {
        caretByte_ = (dir < 0) ? prevUtf8Pos(text_, caretByte_) : nextUtf8Pos(text_, caretByte_);
        if (!shift) selAnchorByte_ = caretByte_;
    }
    preferredCaretX_ = -1.0f;
    resetBlink();
    ensureCaretVisible();
    markDirty();
}

void UiTextArea::moveCaretVertical(const int deltaLines, const bool shift) {
    if (lines_.empty() || windowHost() == nullptr) return;
    UiFontAtlas& font = windowHost()->uiFontAtlas();
    ensureWrapUpToDate(font, windowHost()->uiDpiScale());
    const size_t curLine = findLineForByte(caretByte_);
    if (preferredCaretX_ < 0.0f) {
        preferredCaretX_ = xForByteOnLine(font, curLine, caretByte_);
    }
    const int targetLine = std::clamp(static_cast<int>(curLine) + deltaLines, 0, static_cast<int>(lines_.size()) - 1);
    const float targetY = textRect.y0 + (static_cast<float>(targetLine) + 0.5f) * lineStepPx_ - static_cast<float>(scrollY_);
    caretByte_ = pointToByte(font, preferredCaretX_, targetY);
    if (!shift) selAnchorByte_ = caretByte_;
    resetBlink();
    ensureCaretVisible();
    markDirty();
}

void UiTextArea::selectWordAt(const size_t bytePos) {
    if (text_.empty()) return;
    size_t pos = std::min(bytePos, text_.size());
    if (pos == text_.size() && pos > 0) pos = prevUtf8Pos(text_, pos);
    size_t a = pos;
    size_t b = nextUtf8Pos(text_, pos);
    if (isWordChar(text_[pos])) {
        while (a > 0 && isWordChar(text_[a - 1])) a--;
        while (b < text_.size() && isWordChar(text_[b])) b++;
    }
    selAnchorByte_ = a;
    caretByte_ = b;
    preferredCaretX_ = -1.0f;
    resetBlink();
    markDirty();
}

void UiTextArea::selectLineAt(const size_t bytePos) {
    if (text_.empty()) return;
    size_t a = std::min(bytePos, text_.size());
    while (a > 0 && text_[a - 1] != '\n') a--;
    size_t b = std::min(bytePos, text_.size());
    while (b < text_.size() && text_[b] != '\n') b++;
    if (b < text_.size() && text_[b] == '\n') b++;
    selAnchorByte_ = a;
    caretByte_ = b;
    preferredCaretX_ = -1.0f;
    resetBlink();
    markDirty();
}

bool UiTextArea::onMouseDown(const float x, const float y, const int button, const int mods) {
    if (button != GLFW_MOUSE_BUTTON_LEFT || windowHost() == nullptr) return false;
    requestFocus();
    UiFontAtlas& font = windowHost()->uiFontAtlas();
    ensureWrapUpToDate(font, windowHost()->uiDpiScale());

    const size_t pos = pointToByte(font, x, y);
    const auto now = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastClickTime_).count();
    if (elapsedMs >= 0 && elapsedMs <= 450 && std::abs(static_cast<ptrdiff_t>(pos) - static_cast<ptrdiff_t>(lastClickByte_)) <= 2) {
        clickStreak_ = (clickStreak_ % 3) + 1;
    } else {
        clickStreak_ = 1;
    }
    lastClickTime_ = now;
    lastClickByte_ = pos;

    if (clickStreak_ == 2) {
        selectWordAt(pos);
        return true;
    }
    if (clickStreak_ == 3) {
        selectLineAt(pos);
        return true;
    }

    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    caretByte_ = pos;
    if (!shift) selAnchorByte_ = pos;
    preferredCaretX_ = -1.0f;
    dragSelecting_ = true;
    capturePointer();
    resetBlink();
    markDirty();
    return true;
}

bool UiTextArea::onMouseMove(const float x, const float y) {
    if (!dragSelecting_ || windowHost() == nullptr) return bounds().contains(x, y);
    if (!platform::isPrimaryMouseButtonDown()) {
        dragSelecting_ = false;
        releasePointer();
        markDirty();
        return true;
    }
    // Auto-scroll when dragging above or below the visible text area.
    if (y < textRect.y0) {
        scrollY_ = std::clamp(scrollY_ - static_cast<double>(lineStepPx_) * 0.75, 0.0, maxScrollY_);
        syncScrollbar(windowHost()->uiDpiScale());
    } else if (y > textRect.y1) {
        scrollY_ = std::clamp(scrollY_ + static_cast<double>(lineStepPx_) * 0.75, 0.0, maxScrollY_);
        syncScrollbar(windowHost()->uiDpiScale());
    }
    UiFontAtlas& font = windowHost()->uiFontAtlas();
    ensureWrapUpToDate(font, windowHost()->uiDpiScale());
    const size_t pos = pointToByte(font, x, y);
    if (pos != caretByte_) {
        caretByte_ = pos;
        preferredCaretX_ = -1.0f;
        resetBlink();
        markDirty();
    }
    return true;
}

bool UiTextArea::onMouseUp(const float, const float, const int button, const int) {
    if (button == GLFW_MOUSE_BUTTON_LEFT && dragSelecting_) {
        dragSelecting_ = false;
        releasePointer();
        markDirty();
        return true;
    }
    return false;
}

bool UiTextArea::onScroll(const float, const float dy) {
    if (dy == 0.0f) return false;
    const double next = std::clamp(
            scrollY_ - static_cast<double>(dy) * static_cast<double>(lineStepPx_) * 3.0,
            0.0, maxScrollY_);
    if (next != scrollY_) {
        scrollY_ = next;
        if (windowHost() != nullptr) {
            syncScrollbar(windowHost()->uiDpiScale());
        }
        markDirty();
    }
    return true;
}

bool UiTextArea::onKey(const int key, const int, const int action, const int mods) {
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return false;
    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    if (ctrl && key == GLFW_KEY_A) {
        selectAll();
        return true;
    }
    if (ctrl && key == GLFW_KEY_C) {
        copySelection(/*fallbackAll=*/true);
        return true;
    }
    if (ctrl && key == GLFW_KEY_X) {
        cutSelection();
        return true;
    }
    if (ctrl && key == GLFW_KEY_V) {
        pasteClipboard();
        return true;
    }
    if (ctrl && key == GLFW_KEY_Z) {
        if (shift) redo();
        else undo();
        return true;
    }
    if (ctrl && key == GLFW_KEY_Y) {
        redo();
        return true;
    }
    if (key == GLFW_KEY_LEFT) {
        moveCaretHorizontal(-1, shift);
        return true;
    }
    if (key == GLFW_KEY_RIGHT) {
        moveCaretHorizontal(1, shift);
        return true;
    }
    if (key == GLFW_KEY_UP) {
        moveCaretVertical(-1, shift);
        return true;
    }
    if (key == GLFW_KEY_DOWN) {
        moveCaretVertical(1, shift);
        return true;
    }
    if (key == GLFW_KEY_PAGE_UP) {
        const int pageLines = std::max(1, static_cast<int>(textRect.height() / std::max(1.0f, lineStepPx_)) - 1);
        moveCaretVertical(-pageLines, shift);
        return true;
    }
    if (key == GLFW_KEY_PAGE_DOWN) {
        const int pageLines = std::max(1, static_cast<int>(textRect.height() / std::max(1.0f, lineStepPx_)) - 1);
        moveCaretVertical(pageLines, shift);
        return true;
    }
    if (key == GLFW_KEY_HOME) {
        if (ctrl) {
            caretByte_ = 0;
        } else if (!lines_.empty()) {
            caretByte_ = lines_[findLineForByte(caretByte_)].startByte;
        }
        if (!shift) selAnchorByte_ = caretByte_;
        preferredCaretX_ = -1.0f;
        resetBlink();
        ensureCaretVisible();
        markDirty();
        return true;
    }
    if (key == GLFW_KEY_END) {
        if (ctrl) {
            caretByte_ = text_.size();
        } else if (!lines_.empty()) {
            caretByte_ = lines_[findLineForByte(caretByte_)].endByte;
        }
        if (!shift) selAnchorByte_ = caretByte_;
        preferredCaretX_ = -1.0f;
        resetBlink();
        ensureCaretVisible();
        markDirty();
        return true;
    }
    if (!readOnly && key == GLFW_KEY_BACKSPACE) {
        if (hasSelection()) {
            pushUndoSnapshot();
            deleteSelectionInternal();
        } else if (caretByte_ > 0) {
            pushUndoSnapshot();
            const size_t prev = prevUtf8Pos(text_, caretByte_);
            text_.erase(prev, caretByte_ - prev);
            caretByte_ = prev;
            selAnchorByte_ = prev;
        } else {
            return true;
        }
        preferredCaretX_ = -1.0f;
        wrapDirty_ = true;
        resetBlink();
        if (windowHost() != nullptr) {
            ensureWrapUpToDate(windowHost()->uiFontAtlas(), windowHost()->uiDpiScale());
            ensureCaretVisible();
        }
        if (onTextChanged) onTextChanged();
        markDirty();
        return true;
    }
    if (!readOnly && key == GLFW_KEY_DELETE) {
        if (hasSelection()) {
            pushUndoSnapshot();
            deleteSelectionInternal();
        } else if (caretByte_ < text_.size()) {
            pushUndoSnapshot();
            const size_t next = nextUtf8Pos(text_, caretByte_);
            text_.erase(caretByte_, next - caretByte_);
        } else {
            return true;
        }
        preferredCaretX_ = -1.0f;
        wrapDirty_ = true;
        resetBlink();
        if (windowHost() != nullptr) {
            ensureWrapUpToDate(windowHost()->uiFontAtlas(), windowHost()->uiDpiScale());
            ensureCaretVisible();
        }
        if (onTextChanged) onTextChanged();
        markDirty();
        return true;
    }
    if (!readOnly && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
        insertUtf8Internal("\n", /*recordUndo=*/true);
        return true;
    }
    return false;
}

bool UiTextArea::onChar(const uint32_t codepoint) {
    if (readOnly || codepoint < 32u || codepoint == 127u) return false;
    return insertUtf8Internal(encodeUtf8(codepoint), /*recordUndo=*/true);
}

void UiTextArea::onFocusGained() {
    resetBlink();
    markDirty();
}

void UiTextArea::onFocusLost() {
    if (dragSelecting_) {
        dragSelecting_ = false;
        releasePointer();
    }
    markDirty();
}

void UiTextArea::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    if (!bounds().valid()) return;
    mb.rect(bounds(), ctx.theme.contentBg);
    if (!textRect.valid()) return;

    ensureWrapUpToDate(ctx.font, ctx.dpiScale);
    if (lines_.empty()) return;

    const float s = ctx.dpiScale;
    const size_t firstLine = static_cast<size_t>(std::max(0.0, std::floor(scrollY_ / std::max(1.0f, lineStepPx_))));
    const size_t visibleCount = static_cast<size_t>(std::ceil(textRect.height() / std::max(1.0f, lineStepPx_))) + 2u;
    const size_t endLine = std::min(lines_.size(), firstLine + visibleCount);

    const bool anySel = hasSelection();
    const size_t sMin = selMin();
    const size_t sMax = selMax();
    const ThemeColor selBg = withAlphaScale(ctx.theme.accent, ctx.theme.darkMode ? 0.36f : 0.28f);

    for (size_t i = firstLine; i < endLine; i++) {
        const VisualLine& vl = lines_[i];
        const float y = std::round(textRect.y0 + static_cast<float>(i) * lineStepPx_ - static_cast<float>(scrollY_));
        if (y + lineStepPx_ < textRect.y0 || y > textRect.y1) continue;

        // Draw selection highlight rectangle covering the selected slice of this line.
        if (anySel && sMax > vl.startByte && sMin <= vl.endByte) {
            const size_t ls = std::max(sMin, vl.startByte);
            const size_t le = std::min(sMax, vl.endByte);
            float sx0 = xForByteOnLine(ctx.font, i, ls);
            float sx1 = xForByteOnLine(ctx.font, i, le);
            // If selection extends past this line's newline, add a small trailing highlight width.
            if (sMax > vl.endByte && (i + 1 < lines_.size() && lines_[i + 1].startByte > vl.endByte)) {
                sx1 += dip(6.0f, s);
            }
            if (sx1 > sx0) {
                const float cy0 = std::max(y, textRect.y0);
                const float cy1 = std::min(y + lineStepPx_, textRect.y1);
                if (cy1 > cy0) {
                    mb.rect(sx0, cy0, std::min(sx1, textRect.x1), cy1, selBg, dip(2.0f, s));
                }
            }
        }

        if (vl.endByte > vl.startByte) {
            const std::string lineStr = text_.substr(vl.startByte, vl.endByte - vl.startByte);
            if (vl.isHeading) {
                mb.text(ctx.font, lineStr, UiFontSize::RegularBold,
                        textRect.x0, y, lineStepPx_, /*vCenter=*/true,
                        ctx.theme.accent, &textRect);
            } else if (vl.colonByte != std::string::npos && vl.colonByte > 0 && vl.colonByte + 2 <= lineStr.size()) {
                const std::string keyPart = lineStr.substr(0, vl.colonByte + 2);
                const std::string valPart = lineStr.substr(vl.colonByte + 2);
                const float keyW = ctx.font.measureWidth(keyPart, UiFontSize::Regular);
                mb.text(ctx.font, keyPart, UiFontSize::Regular,
                        textRect.x0, y, lineStepPx_, /*vCenter=*/true,
                        ctx.theme.textSecondary, &textRect);
                mb.text(ctx.font, valPart, UiFontSize::Regular,
                        textRect.x0 + keyW, y, lineStepPx_, /*vCenter=*/true,
                        ctx.theme.textPrimary, &textRect);
            } else {
                mb.text(ctx.font, lineStr, UiFontSize::Regular,
                        textRect.x0, y, lineStepPx_, /*vCenter=*/true,
                        ctx.theme.textPrimary, &textRect);
            }
        }
    }

    // Draw blinking caret when focused and editable.
    if (isCaretVisibleNow()) {
        const size_t cLine = findLineForByte(caretByte_);
        if (cLine >= firstLine && cLine < endLine) {
            const float cx = std::clamp(xForByteOnLine(ctx.font, cLine, caretByte_), textRect.x0, textRect.x1 - 1.0f);
            const float cy = std::round(textRect.y0 + static_cast<float>(cLine) * lineStepPx_ - static_cast<float>(scrollY_));
            const float caretH = std::min(lineStepPx_ - dip(2.0f, s), ctx.font.lineHeight(UiFontSize::Regular));
            const float cy0 = std::max(textRect.y0, cy + (lineStepPx_ - caretH) * 0.5f);
            const float cy1 = std::min(textRect.y1, cy0 + caretH);
            if (cy1 > cy0) {
                mb.rect(cx, cy0, cx + std::max(1.2f, dip(1.4f, s)), cy1, ctx.theme.textPrimary);
            }
        }
    }
}
