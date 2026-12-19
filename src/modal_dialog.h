#pragma once

#include "explorer_theme.h"
#include "explorer_ui.h"
#include "ui_font.h"

#include <chrono>
#include <string>
#include <vector>

enum class ModalTone {
    Danger,    // Red (Delete / error)
    Positive,  // Green (Rename / success / scan)
    Warning,   // Yellow/Amber (Warning / action required)
    Info,      // Blue/Cyan (Info / neutral notice)
    Custom,    // Purple (Special / custom highlight)
};

struct ToastNotification {
    ModalTone tone = ModalTone::Info;
    std::string title;
    std::string message;
    float opacity = 1.0f;
    float yOffsetPx = 0.0f;  // Positive shifts downward (used for rise-in / fade-down motion)
    bool hovered = false;
    bool closeHovered = false;
};

struct ToastLayout {
    UiRect card;
    UiRect closeBtn;
};

enum class ModalHitId {
    None,
    Scrim,
    Card,
    InputBox,
    CancelButton,
    ConfirmButton,
};

struct ModalDialogConfig {
    ModalTone tone = ModalTone::Positive;
    std::string title;
    std::string message;
    std::string confirmLabel = "OK";
    std::string cancelLabel = "Cancel";
    bool hasInput = false;
    std::string initialInput;
    bool selectStemOnly = false;
};

struct ModalDialogLayout {
    int fbWidth = 0;
    int fbHeight = 0;
    float dpiScale = 1.0f;

    UiRect card;
    UiRect footer;
    UiRect bannerArea;
    UiRect contentArea;
    UiRect inputBox;
    UiRect cancelBtn;
    UiRect confirmBtn;
};

struct ModalDialogState {
    ModalDialogConfig config;
    std::string inputText;
    size_t caretPos = 0;       // Byte index in inputText (UTF-8 boundary)
    size_t selAnchor = 0;      // Byte index of selection anchor
    std::string errorText;

    ModalHitId hovered = ModalHitId::None;
    ModalHitId pressed = ModalHitId::None;
    bool draggingSelection = false;
    std::chrono::steady_clock::time_point caretBlinkEpoch{};

    bool finished = false;
    bool accepted = false;

    void init(ModalDialogConfig cfg);

    bool hasSelection() const { return selAnchor != caretPos; }
    size_t selStart() const { return selAnchor < caretPos ? selAnchor : caretPos; }
    size_t selEnd() const { return selAnchor > caretPos ? selAnchor : caretPos; }
    std::string selectedText() const;

    void resetBlink();
    void selectAll();
    void clearSelectionTo(size_t pos);
    void deleteSelection();
    void insertUtf8(const std::string& utf8);
    void backspace();
    void deleteForward();
    void moveLeft(bool shift);
    void moveRight(bool shift);
    void moveHome(bool shift);
    void moveEnd(bool shift);

    // Maps an X pixel coordinate inside layout.inputBox to the nearest UTF-8 byte index.
    size_t byteIndexForInputX(const ModalDialogLayout& layout, UiFontAtlas& font, float clientX) const;
};

ModalDialogLayout computeModalDialogLayout(
        int fbWidth, int fbHeight, float dpiScale,
        const ModalDialogState& state,
        UiFontAtlas& font);

ModalHitId hitTestModalDialog(
        const ModalDialogLayout& layout,
        const ModalDialogState& state,
        float clientX, float clientY);

// Appends the translucent scrim + custom modal dialog card (slanted "!" banner, wrapped text,
// optional input field with selection/caret, and styled buttons) directly into the Vulkan UI mesh.
void appendModalDialogMesh(
        const ModalDialogLayout& layout,
        const ExplorerTheme& theme,
        const ModalDialogState& state,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices);

// Computes layout and appends a styled toast notification popup (left color bar, tone icon,
// dark gray/black card matching our modal dialogs, fuzzy drop shadow, and dismiss X) into the Vulkan UI mesh.
ToastLayout computeToastLayout(
        int fbWidth, int fbHeight, float dpiScale,
        float areaLeft, float areaRight, float bottomMarginPx,
        const ToastNotification& toast,
        UiFontAtlas& font);

void appendToastNotificationMesh(
        int fbWidth, int fbHeight, float dpiScale,
        const ToastLayout& layout,
        const ToastNotification& toast,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices);
