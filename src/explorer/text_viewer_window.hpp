#pragma once

#include "gfx/filament_runtime.hpp"
#include "gfx/filament_window_surface.hpp"
#include "platform/platform.hpp"
#include "ui/ui_scrollbar.hpp"
#include "ui/ui_window.hpp"
#include "ui/window_helpers.hpp"

#include <functional>
#include <string>
#include <vector>

// Reusable cross-platform, themed borderless Vulkan window for read-only scrollable
// text reports (used by the Metadata Inspector and future desktop utilities).
// Inherits UiWindow and composes FilamentWindowSurface + UiScrollbar + UiOverlayStack.
class TextViewerWindow final : public UiWindow {
public:
    TextViewerWindow() = default;
    ~TextViewerWindow() override;

    bool isOpen() const { return open_; }
    bool needsFrequentTick() const;

    void open(
            FilamentRuntime& gfx,
            const MonitorBounds& monitor,
            const std::string& title,
            const std::string& text,
            std::function<void()> onClosed);
    void update(const std::string& title, const std::string& text);
    void close(bool invokeOnClosed = false);
    void tick();

    // IUiWindowHost overrides
    float uiDpiScale() const override;
    UiFontAtlas& uiFontAtlas() override;
    GLFWwindow* uiNativeWindow() const override { return surface_.activeWindow(); }
    void onUiDirty() override { needsRender_ = true; }
    void setUiCursorShape(platform::CursorShape shape) override {
        windowHost_.setCursorShape(0, shape);
    }

private:
    enum class HeaderPart {
        None,
        Copy,
        Minimize,
        Maximize,
        Close,
        DragArea,
    };

    struct VisualLine {
        std::string text;
        bool isHeading = false;
        size_t colonPos = std::string::npos;
    };

    void attachGlfwCallbacks(GLFWwindow* window);
    void rebuildLines();
    void computeLayout(int fbW, int fbH);
    HeaderPart hitTestHeader(float px, float py) const;
    platform::ChromeHit hitTestChrome(float px, float py) const;
    void copyAllToClipboard();
    void toggleMaximize();
    void render(bool waitForPresent = false, bool revealIfFirst = false);

    FilamentRuntime* gfx_ = nullptr;
    platform::WindowHost windowHost_;
    FilamentWindowSurface surface_;
    UiScrollbar scrollbar_;

    bool open_ = false;
    bool shown_ = false;
    bool focused_ = true;
    bool maximized_ = false;
    bool closeRequested_ = false;
    bool needsRender_ = false;
    bool suppressResizeRender_ = false;
    int lastPresentedW_ = 0;
    int lastPresentedH_ = 0;

    WindowRect savedRect_{};
    bool hasSavedRect_ = false;
    WindowRect restoreRect_{};

    std::string title_;
    std::string rawText_;
    std::vector<VisualLine> lines_;
    double scrollY_ = 0.0;
    double maxScrollY_ = 0.0;
    float lineStepPx_ = 20.0f;
    float cachedWrapWidth_ = -1.0f;
    float cachedWrapDpi_ = -1.0f;
    bool linesDirty_ = true;

    UiRect headerRect_{};
    UiRect bodyRect_{};
    UiRect textRect_{};
    UiRect copyBtnRect_{};
    UiRect minBtnRect_{};
    UiRect maxBtnRect_{};
    UiRect closeBtnRect_{};

    HeaderPart hoveredHeader_ = HeaderPart::None;
    HeaderPart pressedHeader_ = HeaderPart::None;
    bool scrollbarDragging_ = false;
    float scrollbarDragOffsetY_ = 0.0f;

    std::function<void()> onClosed_;
};
