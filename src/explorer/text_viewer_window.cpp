#include "explorer/text_viewer_window.hpp"

#include "core/logging.hpp"
#include "ui/ui_icons.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <utility>

TextViewerWindow::~TextViewerWindow() {
    close(/*invokeOnClosed=*/false);
}

bool TextViewerWindow::needsFrequentTick() const {
    return open_ && (needsRender_ || uiDirty || overlays.toast.isActive());
}

float TextViewerWindow::uiDpiScale() const {
    return open_ ? windowHost_.windowDpiScale(0) : 1.0f;
}

UiFontAtlas& TextViewerWindow::uiFontAtlas() {
    return gfx_->getOrCreateFont(uiDpiScale()).atlas;
}

void TextViewerWindow::open(
        FilamentRuntime& gfx,
        const MonitorBounds& monitor,
        const std::string& title,
        const std::string& text,
        std::function<void()> onClosed) {
    gfx_ = &gfx;
    onClosed_ = std::move(onClosed);

    if (open_) {
        update(title, text);
        windowHost_.focusSlot(0);
        return;
    }

    WindowRect initialRect{};
    if (hasSavedRect_ && savedRect_.width >= 320 && savedRect_.height >= 240) {
        initialRect = savedRect_;
    } else {
        const int w = std::min(960, std::max(360, monitor.width - 80));
        const int h = std::min(720, std::max(280, monitor.height - 80));
        initialRect = {
            monitor.x + (monitor.width - w) / 2,
            monitor.y + (monitor.height - h) / 2,
            w,
            h,
        };
    }

    theme = Theme::fromSystem();
    focused_ = true;
    maximized_ = false;
    closeRequested_ = false;
    shown_ = false;
    needsRender_ = true;
    uiDirty = true;
    hoveredHeader_ = HeaderPart::None;
    pressedHeader_ = HeaderPart::None;
    scrollbarDragging_ = false;
    scrollY_ = 0.0;
    title_ = title;
    rawText_ = text;
    linesDirty_ = true;
    overlays.toast.dismiss();

    platform::WindowHostCallbacks cb;
    cb.hasCustomChrome = []() { return true; };
    cb.hitTestOverlayClient = [this](const int x, const int y) {
        return overlays.wantsClientHitTest(*this, x, y);
    };
    cb.hitTestCustomChrome = [this](const int x, const int y) {
        return hitTestChrome(static_cast<float>(x), static_cast<float>(y));
    };
    cb.onCloseRequested = [this]() { closeRequested_ = true; };
    cb.onNeedRender = [this]() { needsRender_ = true; };
    cb.onThemeChanged = [this]() {
        theme = Theme::fromSystem();
        surface_.setClearColor(theme.contentBg.rf(), theme.contentBg.gf(), theme.contentBg.bf(), 1.0f);
        uiDirty = true;
        needsRender_ = true;
    };
    cb.onFocusChanged = [this](const bool f) {
        focused_ = f;
        uiDirty = true;
        needsRender_ = true;
    };
    cb.onCaptionDoubleClick = [this]() { toggleMaximize(); };
    cb.onLiveResizeTick = [this](const bool isFinal) {
        if (suppressResizeRender_ || !shown_ || !open_) return;
        int curW = 0, curH = 0;
        windowHost_.getClientSize(0, curW, curH);
        if (curW <= 0 || curH <= 0) return;
        if (curW != lastPresentedW_ || curH != lastPresentedH_ || (isFinal && (needsRender_ || uiDirty))) {
            render(/*waitForPresent=*/isFinal, /*revealIfFirst=*/false);
        }
    };
    windowHost_.initOwner(initialRect, std::move(cb));

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);

    GLFWwindow* win = glfwCreateWindow(initialRect.width, initialRect.height, title_.c_str(), nullptr, nullptr);
    if (win == nullptr) {
        windowHost_.detachAndDestroy();
        app_log::logError("TextViewerWindow: failed to create GLFW window");
        return;
    }
    glfwSetWindowPos(win, initialRect.x, initialRect.y);
    glfwSetWindowSizeLimits(win, 360, 260, GLFW_DONT_CARE, GLFW_DONT_CARE);
    glfwSetWindowUserPointer(win, this);
    attachGlfwCallbacks(win);

    surface_.activeSlot = 0;
    surface_.slots[0] = WindowSlot{};
    surface_.slots[0].index = 0;
    surface_.slots[0].window = win;
    surface_.slots[1] = WindowSlot{};
    surface_.slots[1].index = 1;
    surface_.slots[1].window = nullptr;

    windowHost_.attachSlot(0, win);
    windowHost_.setTitle(title_);
    windowHost_.setRoundedCorners(0, true);

    surface_.initSceneAndSlots(gfx_->engine, windowHost_, CLEAR_SRGB);
    surface_.setClearColor(theme.contentBg.rf(), theme.contentBg.gf(), theme.contentBg.bf(), 1.0f);

    const float dpi = windowHost_.windowDpiScale(0);
    gfx_->ensureUiInitialized(dpi);
    surface_.ensureUiMaterialInitialized(*gfx_, dpi);

    open_ = true;
    render(/*waitForPresent=*/true, /*revealIfFirst=*/true);
}

void TextViewerWindow::update(const std::string& title, const std::string& text) {
    if (!open_) return;
    title_ = title;
    rawText_ = text;
    scrollY_ = 0.0;
    linesDirty_ = true;
    windowHost_.setTitle(title_);
    uiDirty = true;
    needsRender_ = true;
}

void TextViewerWindow::close(const bool invokeOnClosed) {
    if (!open_) return;
    if (GLFWwindow* win = surface_.activeWindow(); win != nullptr && !maximized_) {
        WindowRect r{};
        glfwGetWindowPos(win, &r.x, &r.y);
        windowHost_.getClientSize(0, r.width, r.height);
        if (r.width >= 320 && r.height >= 240) {
            savedRect_ = r;
            hasSavedRect_ = true;
        }
    }
    open_ = false;
    shown_ = false;
    closeRequested_ = false;
    windowHost_.hideAllSlots();
    if (surface_.engine != nullptr) {
        surface_.flushAndWait();
    }
    surface_.destroy();
    windowHost_.detachAndDestroy();

    if (invokeOnClosed && onClosed_) {
        auto cb = onClosed_;
        cb();
    }
}

void TextViewerWindow::tick() {
    if (!open_) return;
    if (closeRequested_ ||
        (surface_.activeWindow() != nullptr && glfwWindowShouldClose(surface_.activeWindow()))) {
        close(/*invokeOnClosed=*/true);
        return;
    }
    if (overlays.toast.tick(/*modalBlocking=*/false)) {
        uiDirty = true;
        needsRender_ = true;
    }
    if (needsRender_ || uiDirty) {
        render(/*waitForPresent=*/false, /*revealIfFirst=*/false);
    }
}

void TextViewerWindow::copyAllToClipboard() {
    if (rawText_.empty()) return;
    if (platform::copyTextToClipboard(surface_.activeWindow(), rawText_)) {
        overlays.toast.show("Copied", "Metadata report copied to clipboard.", ModalTone::Positive, 1800, /*playChime=*/false);
        uiDirty = true;
        needsRender_ = true;
    }
}

void TextViewerWindow::toggleMaximize() {
    if (!open_ || surface_.activeWindow() == nullptr) return;
    if (!maximized_) {
        WindowRect cur{};
        glfwGetWindowPos(surface_.activeWindow(), &cur.x, &cur.y);
        windowHost_.getClientSize(0, cur.width, cur.height);
        restoreRect_ = cur;
        const platform::Rect wa = windowHost_.monitorWorkAreaForSlot(0);
        maximized_ = true;
        windowHost_.setRoundedCorners(0, false);
        windowHost_.moveAndResizeSlot(0, wa, /*isHidden=*/false, suppressResizeRender_);
    } else {
        maximized_ = false;
        windowHost_.setRoundedCorners(0, true);
        if (restoreRect_.width >= 320 && restoreRect_.height >= 240) {
            windowHost_.moveAndResizeSlot(0, restoreRect_, /*isHidden=*/false, suppressResizeRender_);
        }
    }
    uiDirty = true;
    needsRender_ = true;
    render(/*waitForPresent=*/true, /*revealIfFirst=*/false);
}

void TextViewerWindow::rebuildLines() {
    lines_.clear();
    if (rawText_.empty() || !textRect_.valid()) {
        linesDirty_ = false;
        return;
    }
    UiFontAtlas& font = uiFontAtlas();
    const float maxW = std::max(80.0f, textRect_.width());

    auto wrapSegment = [&](const std::string& src, const bool isHeading) {
        if (src.empty()) {
            lines_.push_back({"", false, std::string::npos});
            return;
        }
        const UiFontSize fsz = isHeading ? UiFontSize::RegularBold : UiFontSize::Regular;
        if (font.measureText(src, fsz).width <= maxW) {
            const size_t colon = isHeading ? std::string::npos : src.find(": ");
            lines_.push_back({src, isHeading, colon});
            return;
        }
        // Word-wrap long lines cleanly (with character fallback for unbroken tokens/URLs).
        size_t start = 0;
        bool firstSub = true;
        while (start < src.size()) {
            std::string rest = src.substr(start);
            if (font.measureText(rest, fsz).width <= maxW) {
                const size_t colon = (firstSub && !isHeading) ? rest.find(": ") : std::string::npos;
                lines_.push_back({std::move(rest), isHeading && firstSub, colon});
                break;
            }
            // Binary search longest UTF-8 prefix that fits maxW.
            size_t lo = 1;
            size_t hi = rest.size();
            size_t fit = 1;
            while (lo <= hi) {
                size_t mid = lo + (hi - lo) / 2;
                while (mid < rest.size() && (static_cast<unsigned char>(rest[mid]) & 0xC0u) == 0x80u) mid++;
                if (mid > hi) mid = hi;
                if (font.measureText(rest.substr(0, mid), fsz).width <= maxW) {
                    fit = mid;
                    if (mid == hi) break;
                    lo = mid + 1;
                } else {
                    if (mid <= 1) break;
                    hi = mid - 1;
                    while (hi > 0 && (static_cast<unsigned char>(rest[hi]) & 0xC0u) == 0x80u) hi--;
                }
            }
            // Prefer breaking at the last space within the fitting prefix.
            size_t cut = fit;
            if (cut < rest.size()) {
                const size_t sp = rest.rfind(' ', cut);
                if (sp != std::string::npos && sp > 0) {
                    cut = sp;
                }
            }
            std::string piece = rest.substr(0, cut);
            const size_t colon = (firstSub && !isHeading) ? piece.find(": ") : std::string::npos;
            lines_.push_back({std::move(piece), isHeading && firstSub, colon});
            start += cut;
            while (start < src.size() && src[start] == ' ') start++;
            firstSub = false;
        }
    };

    std::istringstream in(rawText_);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        const bool isHeading =
                (line.starts_with("===") || line.starts_with("---") ||
                 (!line.empty() && line.front() == '[' && line.back() == ']'));
        wrapSegment(line, isHeading);
    }

    cachedWrapWidth_ = maxW;
    cachedWrapDpi_ = uiDpiScale();
    linesDirty_ = false;
}

void TextViewerWindow::computeLayout(const int fbW, const int fbH) {
    const float dpi = std::clamp(uiDpiScale(), 1.0f, 3.0f);
    const float b = static_cast<float>(computeBorderPx(dpi, maximized_));
    const float x0 = b;
    const float y0 = b;
    const float x1 = std::max(x0, static_cast<float>(fbW) - b);
    const float y1 = std::max(y0, static_cast<float>(fbH) - b);

    const float headerH = dip(38.0f, dpi);
    headerRect_ = {x0, y0, x1, std::min(y1, y0 + headerH)};
    bodyRect_ = {x0, headerRect_.y1, x1, y1};

    const float capBtnW = dip(44.0f, dpi);
    closeBtnRect_ = {x1 - capBtnW, y0, x1, headerRect_.y1};
    maxBtnRect_ = {closeBtnRect_.x0 - capBtnW, y0, closeBtnRect_.x0, headerRect_.y1};
    minBtnRect_ = {maxBtnRect_.x0 - capBtnW, y0, maxBtnRect_.x0, headerRect_.y1};

    const float copyW = dip(72.0f, dpi);
    const float copyH = dip(26.0f, dpi);
    const float copyY = std::round((headerRect_.y0 + headerRect_.y1 - copyH) * 0.5f);
    const float copyX1 = minBtnRect_.x0 - dip(8.0f, dpi);
    copyBtnRect_ = {std::max(x0 + dip(8.0f, dpi), copyX1 - copyW), copyY, copyX1, copyY + copyH};

    const float padX = dip(16.0f, dpi);
    const float padY = dip(12.0f, dpi);
    const float sbReserve = dip(18.0f, dpi);
    textRect_ = {
        bodyRect_.x0 + padX,
        bodyRect_.y0 + padY,
        std::max(bodyRect_.x0 + padX + 40.0f, bodyRect_.x1 - sbReserve - dip(6.0f, dpi)),
        std::max(bodyRect_.y0 + padY + 20.0f, bodyRect_.y1 - padY),
    };

    UiFontAtlas& font = uiFontAtlas();
    lineStepPx_ = std::max(dip(18.0f, dpi), std::ceil(font.lineHeight(UiFontSize::Regular) + dip(3.0f, dpi)));

    if (linesDirty_ || std::abs(cachedWrapWidth_ - textRect_.width()) > 2.0f ||
        std::abs(cachedWrapDpi_ - dpi) > 0.01f) {
        rebuildLines();
    }

    const double totalH = static_cast<double>(lines_.size()) * static_cast<double>(lineStepPx_);
    const double viewH = static_cast<double>(std::max(1.0f, textRect_.height()));
    maxScrollY_ = std::max(0.0, totalH - viewH);
    scrollY_ = std::clamp(scrollY_, 0.0, maxScrollY_);
    scrollbar_.compute(bodyRect_, dpi, scrollY_, maxScrollY_, viewH);
}

TextViewerWindow::HeaderPart TextViewerWindow::hitTestHeader(const float px, const float py) const {
    if (!headerRect_.contains(px, py)) return HeaderPart::None;
    if (closeBtnRect_.contains(px, py)) return HeaderPart::Close;
    if (maxBtnRect_.contains(px, py)) return HeaderPart::Maximize;
    if (minBtnRect_.contains(px, py)) return HeaderPart::Minimize;
    if (copyBtnRect_.contains(px, py)) return HeaderPart::Copy;
    return HeaderPart::DragArea;
}

platform::ChromeHit TextViewerWindow::hitTestChrome(const float px, const float py) const {
    int fbW = 0, fbH = 0;
    windowHost_.getClientSize(0, fbW, fbH);
    const float dpi = std::clamp(uiDpiScale(), 1.0f, 3.0f);
    const bool isCaption = (hitTestHeader(px, py) == HeaderPart::DragArea);
    return hitTestWindowChrome(fbW, fbH, dpi, maximized_, px, py, isCaption);
}

void TextViewerWindow::render(const bool waitForPresent, const bool revealIfFirst) {
    if (!open_ || surface_.engine == nullptr || gfx_ == nullptr) return;
    WindowSlot& slot = surface_.active();
    if (slot.window == nullptr || slot.renderer == nullptr) return;
    if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return;

    int fbW = 0, fbH = 0;
    windowHost_.getClientSize(0, fbW, fbH);
    if (fbW <= 0 || fbH <= 0) return;

    bool resized = false;
    if (!surface_.ensureSwapChainSized(slot, fbW, fbH, windowHost_, resized)) return;

    const float dpi = std::clamp(uiDpiScale(), 1.0f, 3.0f);
    if (surface_.isUiFontBindingStale(*gfx_, dpi)) {
        uiDirty = true;
    }

    if (fbW != slot.viewportWidth || fbH != slot.viewportHeight || uiDirty) {
        slot.viewportWidth = fbW;
        slot.viewportHeight = fbH;
        surface_.setSlotViewport(slot, 0, 0, fbW, fbH);
        computeLayout(fbW, fbH);

        UiFontAtlas& font = uiFontAtlas();
        std::vector<UiVertex> vertices;
        std::vector<uint32_t> indices;

        for (int pass = 0; pass < 2; pass++) {
            const uint64_t genBefore = font.atlasGeneration();
            vertices.clear();
            indices.clear();

            UiMeshBuilder mb(fbW, fbH, vertices, indices);

            // Titlebar surface + bottom divider
            mb.rect(headerRect_, theme.titleBarBg);
            mb.rect(headerRect_.x0, headerRect_.y1 - 1.0f, headerRect_.x1, headerRect_.y1, theme.separator);

            // Body background
            mb.rect(bodyRect_, theme.contentBg);

            // Window title
            const float titleX = headerRect_.x0 + dip(14.0f, dpi);
            const float titleMaxW = std::max(40.0f, copyBtnRect_.x0 - titleX - dip(10.0f, dpi));
            const std::string titleClip = font.truncateToWidth(title_, UiFontSize::RegularBold, titleMaxW);
            mb.text(font, titleClip, UiFontSize::RegularBold,
                    titleX, headerRect_.y0, headerRect_.height(), /*vCenter=*/true,
                    focused_ ? theme.textPrimary : theme.textSecondary, &headerRect_);

            // Copy button
            const bool copyHov = (hoveredHeader_ == HeaderPart::Copy);
            const bool copyPre = (pressedHeader_ == HeaderPart::Copy);
            const ThemeColor copyBg = copyPre ? theme.itemPressed : (copyHov ? theme.itemHover : theme.addressPillBg);
            const float btnRad = dip(4.0f, dpi);
            mb.rect(copyBtnRect_, copyBg, btnRad);
            mb.rect(copyBtnRect_, theme.addressPillBorder, btnRad, 1.0f);
            const std::string copyLbl = "Copy";
            const float copyTw = font.measureText(copyLbl, UiFontSize::Small).width;
            mb.text(font, copyLbl, UiFontSize::Small,
                    std::round((copyBtnRect_.x0 + copyBtnRect_.x1 - copyTw) * 0.5f),
                    copyBtnRect_.y0, copyBtnRect_.height(), /*vCenter=*/true,
                    theme.textPrimary, &copyBtnRect_);

            // Caption buttons (Minimize, Maximize/Restore, Close)
            auto drawCapBtn = [&](const UiRect& r, const UiIcon icon, const bool hov, const bool pre, const bool isClose) {
                if (pre || hov) {
                    const ThemeColor bg = isClose
                            ? (pre ? theme.closePressedBg : theme.closeHoverBg)
                            : (pre ? theme.itemPressed : theme.itemHover);
                    mb.rect(r, bg);
                }
                const ThemeColor fg = (isClose && (hov || pre)) ? ThemeColor{255, 255, 255, 255} : theme.textPrimary;
                drawUiIcon(mb, font, icon, dip(11.0f, dpi),
                        (r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f, fg, dpi);
            };
            drawCapBtn(minBtnRect_, UiIcon::Minimize,
                    hoveredHeader_ == HeaderPart::Minimize, pressedHeader_ == HeaderPart::Minimize, false);
            drawCapBtn(maxBtnRect_, maximized_ ? UiIcon::Restore : UiIcon::Maximize,
                    hoveredHeader_ == HeaderPart::Maximize, pressedHeader_ == HeaderPart::Maximize, false);
            drawCapBtn(closeBtnRect_, UiIcon::Close,
                    hoveredHeader_ == HeaderPart::Close, pressedHeader_ == HeaderPart::Close, true);

            // Scrollable text lines
            if (!lines_.empty() && textRect_.valid()) {
                const size_t firstLine = static_cast<size_t>(std::max(0.0, std::floor(scrollY_ / lineStepPx_)));
                const size_t visibleCount = static_cast<size_t>(std::ceil(textRect_.height() / lineStepPx_)) + 2u;
                const size_t endLine = std::min(lines_.size(), firstLine + visibleCount);

                for (size_t i = firstLine; i < endLine; i++) {
                    const VisualLine& vl = lines_[i];
                    if (vl.text.empty()) continue;
                    const float y = std::round(textRect_.y0 + static_cast<float>(i) * lineStepPx_ - static_cast<float>(scrollY_));
                    if (y + lineStepPx_ < textRect_.y0 || y > textRect_.y1) continue;

                    if (vl.isHeading) {
                        mb.text(font, vl.text, UiFontSize::RegularBold,
                                textRect_.x0, y, lineStepPx_, /*vCenter=*/true,
                                theme.accent, &textRect_);
                    } else if (vl.colonPos != std::string::npos && vl.colonPos > 0 && vl.colonPos + 2 <= vl.text.size()) {
                        const std::string keyPart = vl.text.substr(0, vl.colonPos + 2);
                        const std::string valPart = vl.text.substr(vl.colonPos + 2);
                        const float keyW = font.measureWidth(keyPart, UiFontSize::Regular);
                        mb.text(font, keyPart, UiFontSize::Regular,
                                textRect_.x0, y, lineStepPx_, /*vCenter=*/true,
                                theme.textSecondary, &textRect_);
                        mb.text(font, valPart, UiFontSize::Regular,
                                textRect_.x0 + keyW, y, lineStepPx_, /*vCenter=*/true,
                                theme.textPrimary, &textRect_);
                    } else {
                        mb.text(font, vl.text, UiFontSize::Regular,
                                textRect_.x0, y, lineStepPx_, /*vCenter=*/true,
                                theme.textPrimary, &textRect_);
                    }
                }
            }

            // Scrollbar
            scrollbar_.draw(mb, font, theme, dpi, scrollbarDragging_, scrollbar_.hoveredPart);

            // Outer window border
            const int borderPx = computeBorderPx(dpi, maximized_);
            drawUiWindowBorder(mb, theme, fbW, fbH, dpi, borderPx, focused_);

            // Toast overlay (for Copy feedback)
            overlays.appendMeshes(*this, 0, 0, fbW, fbH, dpi, font, vertices, indices);

            if (font.atlasGeneration() == genBefore) break;
        }

        surface_.syncUiFontTexture(*gfx_, dpi);
        surface_.uploadUiMesh(std::move(vertices), std::move(indices));
        uiDirty = false;
    }

    const bool mustPresent = waitForPresent || resized;
    if (!surface_.presentSlot(slot, mustPresent)) {
        needsRender_ = true;
        return;
    }
    needsRender_ = false;
    lastPresentedW_ = fbW;
    lastPresentedH_ = fbH;

    if (mustPresent || (revealIfFirst && !shown_)) {
        surface_.flushAndWait();
    }
    if (revealIfFirst && !shown_) {
        windowHost_.revealFirstWindow(0);
        shown_ = true;
    }
}

void TextViewerWindow::attachGlfwCallbacks(GLFWwindow* window) {
    glfwSetKeyCallback(window, [](GLFWwindow* w, const int key, const int, const int action, const int mods) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || (action != GLFW_PRESS && action != GLFW_REPEAT)) return;
        const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;
        if (key == GLFW_KEY_ESCAPE || key == GLFW_KEY_Q || (key == GLFW_KEY_I && !ctrl)) {
            self->closeRequested_ = true;
            return;
        }
        if (ctrl && key == GLFW_KEY_C) {
            self->copyAllToClipboard();
            return;
        }
        const double pageStep = std::max(60.0, static_cast<double>(self->textRect_.height()) * 0.85);
        if (key == GLFW_KEY_DOWN || key == GLFW_KEY_J) {
            self->scrollY_ = std::clamp(self->scrollY_ + self->lineStepPx_ * 3.0, 0.0, self->maxScrollY_);
        } else if (key == GLFW_KEY_UP || key == GLFW_KEY_K) {
            self->scrollY_ = std::clamp(self->scrollY_ - self->lineStepPx_ * 3.0, 0.0, self->maxScrollY_);
        } else if (key == GLFW_KEY_PAGE_DOWN || key == GLFW_KEY_SPACE) {
            self->scrollY_ = std::clamp(self->scrollY_ + pageStep, 0.0, self->maxScrollY_);
        } else if (key == GLFW_KEY_PAGE_UP) {
            self->scrollY_ = std::clamp(self->scrollY_ - pageStep, 0.0, self->maxScrollY_);
        } else if (key == GLFW_KEY_HOME) {
            self->scrollY_ = 0.0;
        } else if (key == GLFW_KEY_END) {
            self->scrollY_ = self->maxScrollY_;
        } else {
            return;
        }
        self->uiDirty = true;
        self->needsRender_ = true;
    });

    glfwSetScrollCallback(window, [](GLFWwindow* w, const double, const double yoffset) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || yoffset == 0.0) return;
        const double next = std::clamp(
                self->scrollY_ - yoffset * static_cast<double>(self->lineStepPx_) * 3.0,
                0.0, self->maxScrollY_);
        if (next != self->scrollY_) {
            self->scrollY_ = next;
            self->uiDirty = true;
            self->needsRender_ = true;
        }
    });

    glfwSetMouseButtonCallback(window, [](GLFWwindow* w, const int button, const int action, const int mods) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || button != GLFW_MOUSE_BUTTON_LEFT) return;
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(w, &cx, &cy);
        if (self->overlays.dispatchMouseButton(*self, button, action, mods, cx, cy)) return;

        const float px = static_cast<float>(cx);
        const float py = static_cast<float>(cy);
        if (action == GLFW_RELEASE) {
            if (self->scrollbarDragging_) {
                self->scrollbarDragging_ = false;
                self->uiDirty = true;
                self->needsRender_ = true;
                return;
            }
            const HeaderPart pressed = std::exchange(self->pressedHeader_, HeaderPart::None);
            if (pressed != HeaderPart::None) {
                self->uiDirty = true;
                self->needsRender_ = true;
                if (self->hitTestHeader(px, py) == pressed) {
                    if (pressed == HeaderPart::Close) self->closeRequested_ = true;
                    else if (pressed == HeaderPart::Maximize) self->toggleMaximize();
                    else if (pressed == HeaderPart::Minimize) self->windowHost_.minimizeWindow();
                    else if (pressed == HeaderPart::Copy) self->copyAllToClipboard();
                }
            }
            return;
        }

        if (action != GLFW_PRESS) return;
        const UiScrollbarPart sbPart = self->scrollbar_.hitTestPart(px, py);
        if (sbPart != UiScrollbarPart::None) {
            if (sbPart == UiScrollbarPart::Up || sbPart == UiScrollbarPart::Down) {
                const double step = static_cast<double>(self->lineStepPx_) * 3.0;
                self->scrollY_ = std::clamp(
                        self->scrollY_ + (sbPart == UiScrollbarPart::Up ? -step : step),
                        0.0, self->maxScrollY_);
            } else {
                self->scrollbarDragging_ = true;
                double jumpY = 0.0;
                if (self->scrollbar_.beginDrag(py, self->maxScrollY_, self->scrollbarDragOffsetY_, jumpY)) {
                    self->scrollY_ = jumpY;
                }
            }
            self->uiDirty = true;
            self->needsRender_ = true;
            return;
        }

        const HeaderPart hp = self->hitTestHeader(px, py);
        if (hp != HeaderPart::None && hp != HeaderPart::DragArea) {
            self->pressedHeader_ = hp;
            self->uiDirty = true;
            self->needsRender_ = true;
        }
    });

    glfwSetCursorPosCallback(window, [](GLFWwindow* w, const double xpos, const double ypos) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr) return;
        if (self->overlays.dispatchCursorPos(*self, xpos, ypos)) return;
        const float px = static_cast<float>(xpos);
        const float py = static_cast<float>(ypos);

        if (self->scrollbarDragging_) {
            if (glfwGetMouseButton(w, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                self->scrollbarDragging_ = false;
                self->uiDirty = true;
                self->needsRender_ = true;
                return;
            }
            const double next = self->scrollbar_.scrollForThumbTop(py - self->scrollbarDragOffsetY_, self->maxScrollY_);
            if (next != self->scrollY_) {
                self->scrollY_ = next;
                self->uiDirty = true;
                self->needsRender_ = true;
            }
            self->windowHost_.setCursorShape(0, platform::CursorShape::Arrow);
            return;
        }

        const UiScrollbarPart sbHov = self->scrollbar_.hitTestPart(px, py);
        const HeaderPart hp = self->hitTestHeader(px, py);
        if (sbHov != self->scrollbar_.hoveredPart || hp != self->hoveredHeader_) {
            self->scrollbar_.hoveredPart = sbHov;
            self->hoveredHeader_ = hp;
            self->uiDirty = true;
            self->needsRender_ = true;
        }
        const bool hand = (hp != HeaderPart::None && hp != HeaderPart::DragArea);
        self->windowHost_.setCursorShape(0, hand ? platform::CursorShape::Hand : platform::CursorShape::Arrow);
    });

    glfwSetFramebufferSizeCallback(window, [](GLFWwindow* w, const int width, const int height) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || width <= 0 || height <= 0 || self->suppressResizeRender_) return;
        self->uiDirty = true;
        self->needsRender_ = true;
        if (self->shown_) {
            self->render(/*waitForPresent=*/false, /*revealIfFirst=*/false);
        }
    });

    glfwSetWindowRefreshCallback(window, [](GLFWwindow* w) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || self->suppressResizeRender_ || !self->shown_) return;
        self->render(/*waitForPresent=*/false, /*revealIfFirst=*/false);
    });
}
