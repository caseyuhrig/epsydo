#pragma once

#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_icons.hpp"
#include "ui/ui_primitives.hpp"

#include <functional>
#include <string>

enum class UiButtonStyle {
    Neutral,  // Default neutral button surface
    Tone,     // Accent/tone-colored button (e.g., red reserved for destructive actions)
};

// Shared visual descriptor for rendering any standard button across dialogs and windows
// with one consistent focus, selection, hover, and pressed appearance.
struct UiButtonVisual {
    std::string label;
    UiButtonStyle style = UiButtonStyle::Neutral;
    ModalTone tone = ModalTone::Info;
    UiFontSize fontSize = UiFontSize::Regular;
    float cornerRadiusDip = 7.0f;
    bool enabled = true;
    bool hovered = false;
    bool pressed = false;
    bool focused = false;
    bool selected = false;
};

// Unified button renderer used by UiButton, modal dialogs, and auxiliary windows so every
// focused/selected button shares the exact same highlight treatment regardless of color.
void drawUiButton(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& rect,
        const UiButtonVisual& vis);

// Reusable clickable push-button UiControl leveraging UiControl's base focused/selected/hovered/pressed flags.
class UiButton : public UiControl {
public:
    UiButton() { setFocusable(true); }
    explicit UiButton(std::string text, UiButtonStyle btnStyle = UiButtonStyle::Neutral, ModalTone btnTone = ModalTone::Info)
        : label(std::move(text)), style(btnStyle), tone(btnTone) {
        setFocusable(true);
    }
    ~UiButton() override = default;

    std::string label;
    UiButtonStyle style = UiButtonStyle::Neutral;
    ModalTone tone = ModalTone::Info;
    UiFontSize fontSize = UiFontSize::Regular;
    float cornerRadiusDip = 7.0f;
    std::function<void()> onClick;

    platform::CursorShape cursorShape() const override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    bool onKey(int key, int scancode, int action, int mods) override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    bool armed_ = false;
};
