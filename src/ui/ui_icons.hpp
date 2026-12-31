#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstdint>

// Platform-independent semantic icon identifiers (graphic reference, not a UiControl).
// Resolved to the active platform/theme icon font glyph when available, with built-in
// crisp vector fallbacks in drawUiIcon().
enum class UiIcon {
    None = 0,
    Close,
    Add,
    Minimize,
    Maximize,
    Restore,
    ArrowLeft,
    ArrowRight,
    ArrowUp,
    Refresh,
    ChevronRight,
    ChevronDown,
    ChevronUp,
    ScrollUp,
    ScrollDown,
    Search,
    Pin,
    Check,
    Rename,
    Delete,
    Sort,
    ViewGrid,
    ViewGallery,
    Filter,
    Tools,
    Open,
    NewWindow,
    FolderOpen,
    NewFolder,
    Copy,
    Star,
    Info,
    Archive,
    SendTo,
    Slideshow,
    Transform,
    Resize,
};

// Maps a semantic UiIcon to its Segoe Fluent Icons codepoint (0 if none).
constexpr uint32_t uiIconFluentGlyph(const UiIcon icon) {
    switch (icon) {
        case UiIcon::None:         return 0;
        case UiIcon::Close:        return 0xE8BB;
        case UiIcon::Add:          return 0xE710;
        case UiIcon::Minimize:     return 0xE921;
        case UiIcon::Maximize:     return 0xE922;
        case UiIcon::Restore:      return 0xE923;
        case UiIcon::ArrowLeft:    return 0xE72B;
        case UiIcon::ArrowRight:   return 0xE72A;
        case UiIcon::ArrowUp:      return 0xE74A;
        case UiIcon::Refresh:      return 0xE72C;
        case UiIcon::ChevronRight: return 0xE76C;
        case UiIcon::ChevronDown:  return 0xE70D;
        case UiIcon::ChevronUp:    return 0xE70E;
        case UiIcon::ScrollUp:     return 0xEDDB;
        case UiIcon::ScrollDown:   return 0xEDDC;
        case UiIcon::Search:       return 0xE721;
        case UiIcon::Pin:          return 0xE718;
        case UiIcon::Check:        return 0xE73E;
        case UiIcon::Rename:       return 0xE8AC;
        case UiIcon::Delete:       return 0xE74D;
        case UiIcon::Sort:         return 0xE8CB;
        case UiIcon::ViewGrid:     return 0xE80A;
        case UiIcon::ViewGallery:  return 0xF0E2;
        case UiIcon::Filter:       return 0xE71C;
        case UiIcon::Tools:        return 0xE90F;
        case UiIcon::Open:         return 0xE8E5;
        case UiIcon::NewWindow:    return 0xE8A7;
        case UiIcon::FolderOpen:   return 0xED25;
        case UiIcon::NewFolder:    return 0xE8F4;
        case UiIcon::Copy:         return 0xE8C8;
        case UiIcon::Star:         return 0xE734;
        case UiIcon::Info:         return 0xE946;
        case UiIcon::Archive:      return 0xF012;
        case UiIcon::SendTo:       return 0xE724;
        case UiIcon::Slideshow:    return 0xE786;
        case UiIcon::Transform:    return 0xE7AD;
        case UiIcon::Resize:       return 0xE740;
    }
    return 0;
}

// Draws a semantic icon centered at (cx, cy). Uses the system icon font when present,
// and falls back to crisp vector geometry when no icon font is loaded.
void drawUiIcon(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        UiIcon icon,
        float pxSize,
        float cx, float cy,
        ThemeColor color,
        float dpiScale,
        const UiRect* clip = nullptr,
        ThemeColor restoreBackdrop = {});
