#pragma once

#include "platform/platform.hpp"
#include "ui/theme.hpp"
#include "ui/ui_font.hpp"

struct GLFWwindow;
struct ModalDialogState;
struct ModalDialogLayout;

// Minimal host interface implemented by any Vulkan window (ExplorerWindow, MetadataWindow,
// SettingsWindow, etc.) so generic overlays in src/ui/ (Toast, ContextMenu, Modal) have
// zero coupling to any specific application window.
class IUiWindowHost {
public:
    virtual ~IUiWindowHost() = default;

    virtual const Theme& uiTheme() const = 0;
    virtual float uiDpiScale() const = 0;
    virtual UiFontAtlas& uiFontAtlas() = 0;
    virtual GLFWwindow* uiNativeWindow() const = 0;
    virtual void markUiDirty() = 0;
    virtual void setUiCursorShape(platform::CursorShape shape) = 0;

    // Modal overlay hooks
    virtual bool isModalActive() const = 0;
    virtual ModalDialogState& modalState() = 0;
    virtual const ModalDialogState& modalState() const = 0;
    virtual ModalDialogLayout& modalLayout() = 0;
    virtual void clearModalLayout() = 0;
    virtual void tryConfirmActiveModal() = 0;

    // Toast overlay hooks
    virtual void dismissToast() = 0;
    virtual void toastAreaBounds(
            int uiW, float dpi, float& outLeft, float& outRight, float& outBottomMargin) const {
        outLeft = 0.0f;
        outRight = static_cast<float>(uiW);
        outBottomMargin = 22.0f * dpi;
    }

    // Context menu overlay hooks
    virtual void contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const = 0;
    virtual void closeContextMenu() = 0;
    virtual void invokeContextMenuAction(int actionId) = 0;
};
