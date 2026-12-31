#pragma once

#include "explorer_theme.hpp"
#include "toast_overlay.hpp"
#include "ui_font.hpp"
#include "ui_primitives.hpp"
#include "ui_text_input.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

enum class ModalHitId {
    None,
    Scrim,
    Card,
    InputBox,
    Checkbox,
    CancelButton,
    ConfirmButton,
};

enum class ModalDefaultButton {
    Confirm,
    Cancel,
};

enum class ModalConfirmStyle {
    Neutral,  // Default neutral button surface for non-destructive actions
    Tone,     // Explicit tone-colored button (e.g., red reserved for destructive data operations)
};

struct ModalDialogConfig {
    ModalTone tone = ModalTone::Positive;
    std::string title;
    std::string message;
    std::string confirmLabel = "OK";
    std::string cancelLabel = "Cancel";
    ModalDefaultButton defaultButton = ModalDefaultButton::Confirm;
    ModalConfirmStyle confirmStyle = ModalConfirmStyle::Neutral;
    bool hasInput = false;
    bool isProgress = false;
    std::string initialInput;
    bool selectStemOnly = false;
    std::string checkboxLabel;     // Empty for no checkbox.
    bool checkboxChecked = false;  // Starting value. Holds the user's choice once the dialog closes.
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
    UiRect progressTrack;
    UiRect checkboxRow;
    UiRect cancelBtn;
    UiRect confirmBtn;
};

struct ModalDialogState {
    ModalDialogConfig config;
    UiTextInput input;
    std::string& inputText = input.text;
    size_t& caretPos = input.caretByte;       // Byte index in inputText (UTF-8 boundary)
    size_t& selAnchor = input.selAnchorByte;  // Byte index of selection anchor
    std::string errorText;

    float progressFraction = 0.0f;  // 0.0 .. 1.0 when config.isProgress is true
    bool progressCanceling = false;

    ModalHitId hovered = ModalHitId::None;
    ModalHitId pressed = ModalHitId::None;
    ModalHitId focusedButton = ModalHitId::ConfirmButton;
    bool draggingSelection = false;
    std::chrono::steady_clock::time_point caretBlinkEpoch{};

    bool finished = false;
    bool accepted = false;

    ModalDialogState() = default;
    ModalDialogState(const ModalDialogState& o)
        : config(o.config),
          input(o.input),
          errorText(o.errorText),
          progressFraction(o.progressFraction),
          progressCanceling(o.progressCanceling),
          hovered(o.hovered),
          pressed(o.pressed),
          focusedButton(o.focusedButton),
          draggingSelection(o.draggingSelection),
          caretBlinkEpoch(o.caretBlinkEpoch),
          finished(o.finished),
          accepted(o.accepted) {}
    ModalDialogState& operator=(const ModalDialogState& o) {
        if (this != &o) {
            config = o.config;
            input = o.input;
            errorText = o.errorText;
            progressFraction = o.progressFraction;
            progressCanceling = o.progressCanceling;
            hovered = o.hovered;
            pressed = o.pressed;
            focusedButton = o.focusedButton;
            draggingSelection = o.draggingSelection;
            caretBlinkEpoch = o.caretBlinkEpoch;
            finished = o.finished;
            accepted = o.accepted;
        }
        return *this;
    }
    ModalDialogState(ModalDialogState&& o) noexcept
        : config(std::move(o.config)),
          input(std::move(o.input)),
          errorText(std::move(o.errorText)),
          progressFraction(o.progressFraction),
          progressCanceling(o.progressCanceling),
          hovered(o.hovered),
          pressed(o.pressed),
          focusedButton(o.focusedButton),
          draggingSelection(o.draggingSelection),
          caretBlinkEpoch(o.caretBlinkEpoch),
          finished(o.finished),
          accepted(o.accepted) {}
    ModalDialogState& operator=(ModalDialogState&& o) noexcept {
        if (this != &o) {
            config = std::move(o.config);
            input = std::move(o.input);
            errorText = std::move(o.errorText);
            progressFraction = o.progressFraction;
            progressCanceling = o.progressCanceling;
            hovered = o.hovered;
            pressed = o.pressed;
            focusedButton = o.focusedButton;
            draggingSelection = o.draggingSelection;
            caretBlinkEpoch = o.caretBlinkEpoch;
            finished = o.finished;
            accepted = o.accepted;
        }
        return *this;
    }

    void init(ModalDialogConfig cfg);

    bool hasBothButtons() const {
        return !config.isProgress && !config.cancelLabel.empty() && !config.confirmLabel.empty();
    }

    bool hasCheckbox() const { return !config.checkboxLabel.empty(); }
    void toggleCheckbox() { config.checkboxChecked = !config.checkboxChecked; }

    bool hasSelection() const { return input.hasSelection(); }
    size_t selStart() const { return input.selMin(); }
    size_t selEnd() const { return input.selMax(); }
    std::string selectedText() const { return input.selectedText(); }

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
