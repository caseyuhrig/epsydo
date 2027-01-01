#pragma once

#include "gfx/filament_runtime.hpp"
#include "gfx/filament_window_surface.hpp"
#include "platform/platform.hpp"
#include "ui/ui_text_area.hpp"
#include "ui/ui_window.hpp"
#include "ui/window_helpers.hpp"

#include <functional>
#include <string>

// Reusable cross-platform, themed borderless Vulkan window for scrollable, selectable,
// copyable/editable text reports (used by the Metadata Inspector and future desktop utilities).
// Inherits UiWindow and composes FilamentWindowSurface + UiTextArea + UiOverlayStack + UiInputRouter.
class TextViewerWindow final : public UiWindow {
public:
    TextViewerWindow();
    ~TextViewerWindow() override;

    bool isOpen() const { return open_; }
    bool needsFrequentTick() const;
    bool needsCaretBlinkTick() const;

    void open(
            FilamentRuntime& gfx,
            const MonitorBounds& monitor,
            const std::string& title,
            const std::string& text,
            std::function<void()> onClosed,
            int titleIconLayer = -1);
    void update(const std::string& title, const std::string& text, int titleIconLayer = -1);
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
    void contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const override;
    void closeContextMenu() override;
    void invokeContextMenuAction(int actionId) override;

private:
    enum class HeaderPart {
        None,
        Minimize,
        Maximize,
        Close,
        DragArea,
    };

    enum class ContextAction : int {
        None = 0,
        Undo,
        Redo,
        Cut,
        Copy,
        Paste,
        SelectAll,
    };

    void setupUiTree();
    void attachGlfwCallbacks(GLFWwindow* window);
    void computeHeaderRects(const UiRect& headerRect, float dpi);
    HeaderPart hitTestHeader(float px, float py) const;
    platform::ChromeHit hitTestChrome(float px, float py) const;
    void showContextMenu(int screenX, int screenY);
    void toggleMaximize();
    void render(bool waitForPresent = false, bool revealIfFirst = false);

    FilamentRuntime* gfx_ = nullptr;
    platform::WindowHost windowHost_;
    FilamentWindowSurface surface_;

    UiInteractiveControl* headerControl_ = nullptr;
    UiTextArea* textArea_ = nullptr;

    bool open_ = false;
    bool shown_ = false;
    bool focused_ = true;
    bool maximized_ = false;
    bool closeRequested_ = false;
    bool needsRender_ = false;
    bool suppressResizeRender_ = false;
    bool lastCaretVisible_ = false;
    int lastPresentedW_ = 0;
    int lastPresentedH_ = 0;

    WindowRect savedRect_{};
    bool hasSavedRect_ = false;
    WindowRect restoreRect_{};

    std::string title_;
    int titleIconLayer_ = -1;

    UiRect minBtnRect_{};
    UiRect maxBtnRect_{};
    UiRect closeBtnRect_{};

    HeaderPart hoveredHeader_ = HeaderPart::None;
    HeaderPart pressedHeader_ = HeaderPart::None;

    std::function<void()> onClosed_;
};
