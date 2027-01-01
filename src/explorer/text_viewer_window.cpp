#include "explorer/text_viewer_window.hpp"

#include "core/logging.hpp"
#include "ui/container_layouts.hpp"
#include "ui/ui_icons.hpp"
#include "ui/ui_menu.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

TextViewerWindow::TextViewerWindow() {
    setupUiTree();
}

TextViewerWindow::~TextViewerWindow() {
    close(/*invokeOnClosed=*/false);
}

void TextViewerWindow::setupUiTree() {
    auto dock = std::make_unique<DockLayout>(rootControl);
    DockLayout* dockPtr = dock.get();
    setLayoutManager(std::move(dock));

    headerControl_ = rootControl.emplaceChild<UiInteractiveControl>();
    headerControl_->setSizeHint({0.0f, 38.0f});
    dockPtr->setDock(headerControl_, UiDock::Top);

    textArea_ = rootControl.emplaceChild<UiTextArea>();
    textArea_->highlightMetadataSyntax = true;
    textArea_->readOnly = true;
    textArea_->onCopied = [this](const std::string&) {
        overlays.toast.show("Copied", "Copied to clipboard.", ModalTone::Positive, 1500, /*playChime=*/false);
        markUiDirty();
    };
    dockPtr->setDock(textArea_, UiDock::Fill);

    headerControl_->onCursorShape = [this]() {
        return (hoveredHeader_ != HeaderPart::None && hoveredHeader_ != HeaderPart::DragArea)
                ? platform::CursorShape::Hand
                : platform::CursorShape::Arrow;
    };
    headerControl_->onMouseMoveCb = [this](const float x, const float y) -> bool {
        const HeaderPart hp = hitTestHeader(x, y);
        if (hp != hoveredHeader_) {
            hoveredHeader_ = hp;
            markUiDirty();
        }
        return hp != HeaderPart::None;
    };
    headerControl_->onMouseLeaveCb = [this]() {
        if (hoveredHeader_ != HeaderPart::None || pressedHeader_ != HeaderPart::None) {
            hoveredHeader_ = HeaderPart::None;
            pressedHeader_ = HeaderPart::None;
            markUiDirty();
        }
    };
    headerControl_->onMouseDownCb = [this](const float x, const float y, const int button, const int) -> bool {
        if (button != GLFW_MOUSE_BUTTON_LEFT) return false;
        const HeaderPart hp = hitTestHeader(x, y);
        if (hp == HeaderPart::None || hp == HeaderPart::DragArea) return false;
        pressedHeader_ = hp;
        markUiDirty();
        return true;
    };
    headerControl_->onMouseUpCb = [this](const float x, const float y, const int button, const int) -> bool {
        if (button != GLFW_MOUSE_BUTTON_LEFT || pressedHeader_ == HeaderPart::None) return false;
        const HeaderPart armed = std::exchange(pressedHeader_, HeaderPart::None);
        markUiDirty();
        if (hitTestHeader(x, y) == armed) {
            if (armed == HeaderPart::Close) closeRequested_ = true;
            else if (armed == HeaderPart::Maximize) toggleMaximize();
            else if (armed == HeaderPart::Minimize) windowHost_.minimizeWindow();
        }
        return true;
    };
}

bool TextViewerWindow::needsFrequentTick() const {
    return open_ && (needsRender_ || uiDirty || overlays.toast.isActive());
}

bool TextViewerWindow::needsCaretBlinkTick() const {
    return open_ && focused_ && textArea_ != nullptr && textArea_->focused() && !textArea_->readOnly;
}

float TextViewerWindow::uiDpiScale() const {
    return open_ ? windowHost_.windowDpiScale(0) : 1.0f;
}

UiFontAtlas& TextViewerWindow::uiFontAtlas() {
    return gfx_->getOrCreateFont(uiDpiScale()).atlas;
}

void TextViewerWindow::contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const {
    outOffX = 0;
    outOffY = 0;
    outW = 0;
    outH = 0;
    if (open_) {
        windowHost_.getClientSize(0, outW, outH);
    }
}

void TextViewerWindow::closeContextMenu() {
    if (overlays.contextMenu.close()) {
        markUiDirty();
    }
}

void TextViewerWindow::invokeContextMenuAction(const int actionId) {
    if (textArea_ == nullptr) return;
    switch (static_cast<ContextAction>(actionId)) {
        case ContextAction::Undo: textArea_->undo(); break;
        case ContextAction::Redo: textArea_->redo(); break;
        case ContextAction::Cut: textArea_->cutSelection(); break;
        case ContextAction::Copy: textArea_->copySelection(/*fallbackAll=*/false); break;
        case ContextAction::Paste: textArea_->pasteClipboard(); break;
        case ContextAction::SelectAll:
            inputRouter.setFocus(textArea_);
            textArea_->selectAll();
            break;
        default:
            break;
    }
}

void TextViewerWindow::showContextMenu(const int screenX, const int screenY) {
    if (!open_ || textArea_ == nullptr) return;
    int cx = 0, cy = 0;
    if (!windowHost_.screenToClient(0, screenX, screenY, cx, cy)) return;
    if (!textArea_->bounds().contains(static_cast<float>(cx), static_cast<float>(cy))) return;

    inputRouter.setFocus(textArea_);

    const char* clip = (surface_.activeWindow() != nullptr) ? glfwGetClipboardString(surface_.activeWindow()) : nullptr;
    const bool hasClip = (clip != nullptr && *clip != '\0');
    const bool hasSel = textArea_->hasSelection();
    const bool hasText = !textArea_->text().empty();
    const bool editable = !textArea_->readOnly;

    UiMenuModel model;
    auto push = [&](const ContextAction act, const std::string& label, const std::string& shortcut, const bool enabled) {
        UiMenuItem item;
        item.actionId = static_cast<int>(act);
        item.label = label;
        item.shortcut = shortcut;
        item.enabled = enabled;
        model.items.push_back(std::move(item));
    };
    auto pushSep = [&]() {
        UiMenuItem sep;
        sep.isSeparator = true;
        model.items.push_back(sep);
    };

    push(ContextAction::Undo, "Undo", "Ctrl+Z", editable && textArea_->canUndo());
    push(ContextAction::Redo, "Redo", "Ctrl+Y", editable && textArea_->canRedo());
    pushSep();
    push(ContextAction::Cut, "Cut", "Ctrl+X", editable && hasSel);
    push(ContextAction::Copy, "Copy", "Ctrl+C", hasSel);
    push(ContextAction::Paste, "Paste", "Ctrl+V", editable && hasClip);
    pushSep();
    push(ContextAction::SelectAll, "Select All", "Ctrl+A", hasText);

    overlays.contextMenu.open(std::move(model), static_cast<float>(cx), static_cast<float>(cy),
            {}, {}, false, false);
    int fbW = 0, fbH = 0;
    windowHost_.getClientSize(0, fbW, fbH);
    overlays.contextMenu.layout(fbW, fbH, uiDpiScale(), uiFontAtlas());
    markUiDirty();
}

void TextViewerWindow::open(
        FilamentRuntime& gfx,
        const MonitorBounds& monitor,
        const std::string& title,
        const std::string& text,
        std::function<void()> onClosed,
        const int titleIconLayer) {
    gfx_ = &gfx;
    onClosed_ = std::move(onClosed);

    if (open_) {
        update(title, text, titleIconLayer);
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
    title_ = title;
    titleIconLayer_ = titleIconLayer;
    overlays.toast.dismiss();
    overlays.contextMenu.close();
    inputRouter.clearAll();
    if (textArea_ != nullptr) {
        textArea_->setText(text, /*resetUndo=*/true);
    }

    platform::WindowHostCallbacks cb;
    cb.hasCustomChrome = []() { return true; };
    cb.hitTestOverlayClient = [this](const int x, const int y) {
        return overlays.wantsClientHitTest(*this, x, y);
    };
    cb.hitTestCustomChrome = [this](const int x, const int y) {
        return hitTestChrome(static_cast<float>(x), static_cast<float>(y));
    };
    cb.onNonClientMouseDown = [this]() {
        if (overlays.contextMenu.isOpen()) {
            closeContextMenu();
            render(/*waitForPresent=*/false, /*revealIfFirst=*/false);
        }
    };
    cb.onContextMenuRequested = [this](const int sx, const int sy) {
        showContextMenu(sx, sy);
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
        if (!f) {
            closeContextMenu();
        }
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
    inputRouter.setFocus(textArea_);
    // Populate swapchain while hidden, reveal + focus, then present once more directly into
    // the visible HWND so Windows DWM unconditionally latches the live Vulkan surface.
    render(/*waitForPresent=*/true, /*revealIfFirst=*/true);
    windowHost_.focusSlot(0);
}

void TextViewerWindow::update(const std::string& title, const std::string& text, const int titleIconLayer) {
    if (!open_) return;
    title_ = title;
    titleIconLayer_ = titleIconLayer;
    if (textArea_ != nullptr) {
        textArea_->setText(text, /*resetUndo=*/true);
    }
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
    overlays.contextMenu.close();
    overlays.toast.dismiss();
    inputRouter.clearAll();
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
    if (textArea_ != nullptr && textArea_->focused()) {
        const bool vis = textArea_->isCaretVisibleNow();
        if (vis != lastCaretVisible_) {
            lastCaretVisible_ = vis;
            uiDirty = true;
            needsRender_ = true;
        }
    }
    if (needsRender_ || uiDirty) {
        render(/*waitForPresent=*/false, /*revealIfFirst=*/false);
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

void TextViewerWindow::computeHeaderRects(const UiRect& headerRect, const float dpi) {
    minBtnRect_ = {};
    maxBtnRect_ = {};
    closeBtnRect_ = {};
    if (!headerRect.valid()) return;

    const float capBtnW = dip(44.0f, dpi);
    closeBtnRect_ = {headerRect.x1 - capBtnW, headerRect.y0, headerRect.x1, headerRect.y1};
    maxBtnRect_ = {closeBtnRect_.x0 - capBtnW, headerRect.y0, closeBtnRect_.x0, headerRect.y1};
    minBtnRect_ = {maxBtnRect_.x0 - capBtnW, headerRect.y0, maxBtnRect_.x0, headerRect.y1};
}

TextViewerWindow::HeaderPart TextViewerWindow::hitTestHeader(const float px, const float py) const {
    if (headerControl_ == nullptr || !headerControl_->bounds().contains(px, py)) return HeaderPart::None;
    if (closeBtnRect_.contains(px, py)) return HeaderPart::Close;
    if (maxBtnRect_.contains(px, py)) return HeaderPart::Maximize;
    if (minBtnRect_.contains(px, py)) return HeaderPart::Minimize;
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

        performLayout(fbW, fbH, maximized_);
        const UiRect headerRect = (headerControl_ != nullptr) ? headerControl_->bounds() : UiRect{};
        computeHeaderRects(headerRect, dpi);

        UiFontAtlas& font = uiFontAtlas();
        std::vector<UiVertex> vertices;
        std::vector<uint32_t> indices;

        for (int pass = 0; pass < 2; pass++) {
            const uint64_t genBefore = font.atlasGeneration();
            vertices.clear();
            indices.clear();

            UiMeshBuilder mb(fbW, fbH, vertices, indices);
            const UiRenderContext rctx{font, theme, dpi};

            // Render rootControl (including UiTextArea + its child UiScrollbar).
            rootControl.render(mb, rctx);

            // Paint custom titlebar chrome on top of headerControl_'s bounds.
            if (headerRect.valid()) {
                const ThemeColor barBg = focused_ ? theme.titleBarBg : theme.titleBarInactiveBg;
                mb.rect(headerRect, barBg);
                mb.rect(headerRect.x0, headerRect.y1 - 1.0f, headerRect.x1, headerRect.y1, theme.separator);

                float titleX = headerRect.x0 + dip(10.0f, dpi);
                const float iconSz = dip(16.0f, dpi);
                const float cy = (headerRect.y0 + headerRect.y1) * 0.5f;
                if (titleIconLayer_ >= 0 && titleX + iconSz <= minBtnRect_.x0 - dip(8.0f, dpi)) {
                    mb.iconQuad(titleX, cy - iconSz * 0.5f, titleX + iconSz, cy + iconSz * 0.5f, titleIconLayer_);
                    titleX += iconSz + dip(7.0f, dpi);
                }
                const float titleMaxW = std::max(40.0f, minBtnRect_.x0 - titleX - dip(10.0f, dpi));
                const std::string titleClip = font.truncateToWidth(title_, UiFontSize::Regular, titleMaxW);
                mb.text(font, titleClip, UiFontSize::Regular,
                        titleX, headerRect.y0, headerRect.height(), /*vCenter=*/true,
                        focused_ ? theme.textPrimary : theme.textSecondary, &headerRect);

                auto drawCapBtn = [&](const UiRect& r, const UiIcon icon, const bool hov, const bool pre, const bool isClose) {
                    if (pre || hov) {
                        const ThemeColor bg = isClose
                                ? (pre ? theme.closePressedBg : theme.closeHoverBg)
                                : (pre ? theme.itemPressed : theme.itemHover);
                        mb.rect(r, bg);
                    }
                    const ThemeColor fg = (isClose && (hov || pre)) ? ThemeColor{255, 255, 255, 255} : theme.textPrimary;
                    drawUiIcon(mb, font, icon, dip(11.0f, dpi),
                            (r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f, fg, dpi, nullptr, barBg);
                };
                drawCapBtn(minBtnRect_, UiIcon::Minimize,
                        hoveredHeader_ == HeaderPart::Minimize, pressedHeader_ == HeaderPart::Minimize, false);
                drawCapBtn(maxBtnRect_, maximized_ ? UiIcon::Restore : UiIcon::Maximize,
                        hoveredHeader_ == HeaderPart::Maximize, pressedHeader_ == HeaderPart::Maximize, false);
                drawCapBtn(closeBtnRect_, UiIcon::Close,
                        hoveredHeader_ == HeaderPart::Close, pressedHeader_ == HeaderPart::Close, true);
            }

            // Outer window border
            const int borderPx = computeBorderPx(dpi, maximized_);
            drawUiWindowBorder(mb, theme, fbW, fbH, dpi, borderPx, focused_);

            // Overlays (Toast + ContextMenu)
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
        // Present once more directly into the now-visible HWND so Windows DWM unconditionally
        // latches the Vulkan swapchain surface (presents while WS_VISIBLE==0 can be ignored by DWM).
        if (surface_.presentSlot(slot, /*mustPresent=*/true)) {
            surface_.flushAndWait();
        }
    }
}

void TextViewerWindow::attachGlfwCallbacks(GLFWwindow* window) {
    glfwSetKeyCallback(window, [](GLFWwindow* w, const int key, const int scancode, const int action, const int mods) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr) return;
        if (self->overlays.dispatchKey(*self, key, scancode, action, mods)) return;
        if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
            self->closeRequested_ = true;
            return;
        }
        self->inputRouter.dispatchKey(self, key, scancode, action, mods);
    });

    glfwSetCharCallback(window, [](GLFWwindow* w, const unsigned int codepoint) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr) return;
        self->inputRouter.dispatchChar(self, codepoint);
    });

    glfwSetScrollCallback(window, [](GLFWwindow* w, const double xoffset, const double yoffset) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || yoffset == 0.0) return;
        self->inputRouter.dispatchScroll(self, static_cast<float>(xoffset), static_cast<float>(yoffset));
    });

    glfwSetMouseButtonCallback(window, [](GLFWwindow* w, const int button, const int action, const int mods) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr) return;
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(w, &cx, &cy);
        if (action == GLFW_PRESS) {
            self->inputRouter.dispatchMouseDown(self, static_cast<float>(cx), static_cast<float>(cy), button, mods);
        } else if (action == GLFW_RELEASE) {
            self->inputRouter.dispatchMouseUp(self, static_cast<float>(cx), static_cast<float>(cy), button, mods);
        }
    });

    glfwSetCursorPosCallback(window, [](GLFWwindow* w, const double xpos, const double ypos) {
        auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w));
        if (self == nullptr) return;
        self->inputRouter.dispatchMouseMove(self, static_cast<float>(xpos), static_cast<float>(ypos));
    });

    glfwSetCursorEnterCallback(window, [](GLFWwindow* w, const int entered) {
        if (entered == GLFW_FALSE) {
            if (auto* self = static_cast<TextViewerWindow*>(glfwGetWindowUserPointer(w)); self != nullptr) {
                self->inputRouter.dispatchMouseLeave(self);
            }
        }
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
