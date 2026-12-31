#include "explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// =============================================================================
// Shared keyboard shortcuts & GLFW window input callbacks
// =============================================================================

bool ExplorerWindow::handleSharedViewKey(const int key, const int action, const int mods) {
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    if (action == GLFW_PRESS) {
        if (ctrlOnly && key == GLFW_KEY_C) {
            if ((mods & GLFW_MOD_SHIFT) != 0) {
                enqueueCommand(WindowCommandKind::CopyPath);
            } else {
                enqueueCommand(WindowCommandKind::CopyImage);
            }
            return true;
        }
        if (key == GLFW_KEY_F2 && noMods) {
            enqueueCommand(WindowCommandKind::Rename);
            return true;
        }
        if (key == GLFW_KEY_T && noMods) {
            enqueueCommand(WindowCommandKind::ToggleThumbnailMode);
            return true;
        }
        if (key == GLFW_KEY_B && noMods) {
            enqueueCommand(WindowCommandKind::ToggleBlackBackground);
            return true;
        }
        if (key == GLFW_KEY_S && noMods) {
            enqueueCommand(WindowCommandKind::CycleSort);
            return true;
        }
        if (key == GLFW_KEY_SPACE && noMods) {
            enqueueCommand(WindowCommandKind::ToggleFavorite);
            return true;
        }
        if (key == GLFW_KEY_M && noMods) {
            enqueueCommand(WindowCommandKind::MoveFavorites);
            return true;
        }
        if (key == GLFW_KEY_I && noMods) {
            enqueueCommand(WindowCommandKind::ToggleInfo);
            return true;
        }
        if ((key == GLFW_KEY_D || key == GLFW_KEY_DELETE) && noMods) {
            enqueueCommand(WindowCommandKind::Delete);
            return true;
        }
        if (key == GLFW_KEY_TAB && noMods) {
            enqueueCommand(WindowCommandKind::ToggleHud);
            return true;
        }
        if (key == GLFW_KEY_P && noMods) {
            enqueueCommand(WindowCommandKind::ToggleSlideshow);
            return true;
        }
        if ((key == GLFW_KEY_BACKSPACE && noMods) ||
            (key == GLFW_KEY_UP && (mods & GLFW_MOD_ALT) != 0)) {
            enqueueCommand(WindowCommandKind::ParentFolder);
            return true;
        }
        if (key == GLFW_KEY_F11 ||
            ((key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) && (mods & GLFW_MOD_ALT))) {
            enqueueCommand(WindowCommandKind::ToggleFullscreen);
            return true;
        }
    }

    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (noMods) {
            if (key == GLFW_KEY_RIGHT_BRACKET) {
                enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepFavorite, 1));
                return true;
            }
            if (key == GLFW_KEY_LEFT_BRACKET) {
                enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepFavorite, -1));
                return true;
            }
        }
    }
    return false;
}

namespace {

size_t searchByteIndexForX(ExplorerWindow& app, const float clientX) {
    const float s = std::max(1.0f, app.explorerRegions.dpiScale);
    const UiRect& pill = app.explorerRegions.searchPill;
    if (!pill.valid()) return app.searchInput.text.size();
    const float textX = pill.x0 + dip(EXPLORER_SEARCH_PAD_LEFT_DIP, s);
    const float textRight = pill.x1 - dip(EXPLORER_SEARCH_PAD_RIGHT_DIP, s);
    const float availW = std::max(0.0f, textRight - textX);
    return app.searchInput.byteIndexForX(
            app.uiFontForWindow(), UiFontSize::Regular,
            textX, availW, dip(EXPLORER_SEARCH_CARET_MARGIN_DIP, s), clientX);
}

void onChar(GLFWwindow* window, const unsigned int codepoint) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    if (app->overlays.dispatchChar(*app, codepoint)) return;
    if (!app->thumbnailMode || !app->searchFocused) return;
    if (codepoint < 32u || codepoint == 127u) return;

    std::string utf8;
    if (codepoint < 0x80u) {
        utf8.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800u) {
        utf8.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint < 0x10000u) {
        utf8.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0x10FFFFu) {
        utf8.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    if (!utf8.empty()) {
        if (codepoint == '/' && std::exchange(app->ignoreNextSearchSlash, false)) {
            return;
        }
        if (app->searchInput.insertUtf8(utf8)) {
            app->searchCaretEpoch = std::chrono::steady_clock::now();
            app->applyActiveFiltersAndRefresh(true);
        }
    }
}

void onKey(GLFWwindow* window, const int key, const int scancode, const int action, const int mods) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    if (app->overlays.dispatchKey(*app, key, scancode, action, mods)) return;
    if (app->transferInProgress) return;
    app->activeViewMode().onKey(*app, key, scancode, action, mods);
}

void onMouseButton(GLFWwindow* window, const int button, const int action, const int mods) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    double cx = 0.0, cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    if (app->overlays.dispatchMouseButton(*app, button, action, mods, cx, cy)) return;
    if (app->transferInProgress) return;

    if (!app->thumbnailMode) {
        if (button == GLFW_MOUSE_BUTTON_MIDDLE && action == GLFW_PRESS) {
            app->enqueueCommand(WindowCommandKind::ResetZoom);
            return;
        }
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            if (action == GLFW_PRESS && app->isImageZoomed()) {
                int sx = 0, sy = 0;
                if (platform::cursorScreenPos(sx, sy)) {
                    app->panLastCursorX = static_cast<double>(sx);
                    app->panLastCursorY = static_cast<double>(sy);
                } else {
                    app->panLastCursorX = cx;
                    app->panLastCursorY = cy;
                }
                app->panningImage = true;
            } else if (action == GLFW_RELEASE) {
                app->panningImage = false;
            }
        }
        return;
    }

    const bool middleClick = (button == GLFW_MOUSE_BUTTON_MIDDLE);

    if ((button == GLFW_MOUSE_BUTTON_LEFT || button == GLFW_MOUSE_BUTTON_MIDDLE) && action == GLFW_RELEASE) {
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            if (app->searchDragSelecting) {
                app->searchDragSelecting = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            if (app->tabDragging) {
                app->cancelTabDrag();
                return;
            }
            if (app->navSplitterDragging) {
                app->navSplitterDragging = false;
                const int savedNavW = app->navPaneWidthDip;
                app->updateFolderSettings([savedNavW](AppSettings& s) { s.navPaneWidthDip = savedNavW; });
            }
            if (app->navScrollbarDragging) {
                app->navScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
            }
            if (app->gridScrollbarDragging) {
                app->gridScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
            }
            if (std::exchange(app->pendingDoubleClickOpen, false)) {
                const int releaseHit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
                if (releaseHit >= 0 && static_cast<size_t>(releaseHit) == app->lastClickedThumb) {
                    app->enqueueCommand(WindowCommandKind::OpenSelectedThumb);
                }
                return;
            }
        }
        if (app->explorerPressedHit.action != ExplorerActionId::None &&
            middleClick == app->explorerPressedMiddle) {
            const ExplorerHitResult pressed = std::exchange(app->explorerPressedHit, {});
            app->explorerPressedMiddle = false;
            app->explorerState.pressed = {};
            app->uiDirty = true;
            app->needsRender = true;

            const ExplorerHitResult releaseHit = hitTestExplorerUi(
                    app->explorerRegions, app->explorerState, static_cast<float>(cx), static_cast<float>(cy));
            if (releaseHit.action == pressed.action &&
                releaseHit.index == pressed.index &&
                releaseHit.nodeId == pressed.nodeId) {
                app->handleExplorerAction(pressed, middleClick);
            }
        }
        return;
    }

    if ((button != GLFW_MOUSE_BUTTON_LEFT && button != GLFW_MOUSE_BUTTON_MIDDLE) || action != GLFW_PRESS) return;

    const ExplorerHitResult uiHit = hitTestExplorerUi(
            app->explorerRegions, app->explorerState, static_cast<float>(cx), static_cast<float>(cy));
    if (uiHit.action == ExplorerActionId::SearchClear && !middleClick) {
        app->searchInput.text.clear();
        app->searchInput.caretByte = 0;
        app->searchInput.selAnchorByte = 0;
        app->searchDragSelecting = false;
        app->searchCaretEpoch = std::chrono::steady_clock::now();
        app->applyActiveFiltersAndRefresh(true);
        return;
    }
    if (uiHit.action == ExplorerActionId::SearchBoxClick && !middleClick) {
        app->closeDropdown();
        const bool wasFocused = app->searchFocused;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        const size_t pos = searchByteIndexForX(*app, static_cast<float>(cx));
        app->searchFocused = true;
        if (wasFocused && shift) {
            app->searchInput.caretByte = pos;
        } else {
            app->searchInput.clearSelectionTo(pos);
        }
        app->searchDragSelecting = true;
        app->searchCaretEpoch = std::chrono::steady_clock::now();
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (app->searchFocused) {
        app->searchFocused = false;
        app->searchDragSelecting = false;
        app->uiDirty = true;
        app->needsRender = true;
    }
    if (uiHit.action == ExplorerActionId::DropdownDismiss) {
        app->closeDropdown();
        return;
    }
    if (uiHit.action == ExplorerActionId::DropdownBackdrop) {
        return;
    }
    if (!middleClick &&
        (uiHit.action == ExplorerActionId::CmdSortMenu ||
         uiHit.action == ExplorerActionId::CmdViewMenu ||
         uiHit.action == ExplorerActionId::CmdFilterMenu ||
         uiHit.action == ExplorerActionId::CmdToolsMenu)) {
        app->handleExplorerAction(uiHit, false);
        return;
    }
    if (uiHit.action == ExplorerActionId::NavSplitter && !middleClick) {
        app->navSplitterDragging = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbarUp && !middleClick) {
        const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 3.0f);
        app->navScrollY = std::clamp(app->navScrollY - step, 0.0f, app->explorerRegions.navMaxScrollY);
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbarDown && !middleClick) {
        const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 3.0f);
        app->navScrollY = std::clamp(app->navScrollY + step, 0.0f, app->explorerRegions.navMaxScrollY);
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbar && !middleClick) {
        const UiRect& th = app->explorerRegions.navScrollbarThumb;
        app->navScrollbarDragging = true;
        if (th.valid() && static_cast<float>(cy) >= th.y0 && static_cast<float>(cy) <= th.y1) {
            app->navScrollbarDragOffsetY = static_cast<float>(cy) - th.y0;
        } else {
            app->navScrollbarDragOffsetY = th.height() * 0.5f;
            app->scrollNavToThumbTop(static_cast<float>(cy) - app->navScrollbarDragOffsetY);
        }
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbarUp && !middleClick) {
        const double step = static_cast<double>(std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap)) * 0.6;
        app->thumbScrollY = std::clamp(app->thumbScrollY - step, 0.0, app->explorerState.gridMaxScrollY);
        app->thumbQueueDirty = true;
        app->thumbGridDirty = true;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbarDown && !middleClick) {
        const double step = static_cast<double>(std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap)) * 0.6;
        app->thumbScrollY = std::clamp(app->thumbScrollY + step, 0.0, app->explorerState.gridMaxScrollY);
        app->thumbQueueDirty = true;
        app->thumbGridDirty = true;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbar && !middleClick) {
        const UiRect& th = app->explorerRegions.gridScrollbarThumb;
        app->gridScrollbarDragging = true;
        if (th.valid() && static_cast<float>(cy) >= th.y0 && static_cast<float>(cy) <= th.y1) {
            app->gridScrollbarDragOffsetY = static_cast<float>(cy) - th.y0;
        } else {
            app->gridScrollbarDragOffsetY = th.height() * 0.5f;
            app->scrollGridToThumbTop(static_cast<float>(cy) - app->gridScrollbarDragOffsetY);
        }
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    // Switching tabs with left-click fires immediately on press and arms tab drag/tear-off;
    // all window/toolbar/nav buttons arm on press and execute on mouse-up.
    if (uiHit.action == ExplorerActionId::TabSelect && !middleClick) {
        app->handleExplorerAction(uiHit, false);
        if (uiHit.index >= 0 && static_cast<size_t>(uiHit.index) < app->explorerTabs.size()) {
            app->tabDragging = true;
            app->tabDragIndex = static_cast<size_t>(uiHit.index);
            app->tabDragStartX = static_cast<float>(cx);
            app->tabDragStartY = static_cast<float>(cy);
            app->tabDragOffsetX = 0.0f;
            app->tabDragDetachThresholdDip = 10.0f;
            if (app->tabDragIndex < app->explorerRegions.tabRects.size()) {
                app->tabDragGrabOffsetX = std::clamp(
                        static_cast<float>(cx) - app->explorerRegions.tabRects[app->tabDragIndex].x0,
                        16.0f, 180.0f);
            } else {
                app->tabDragGrabOffsetX = 60.0f;
            }
            app->windowHost.setMouseCapture(app->activeSlot, true);
        }
        return;
    }
    if (uiHit.action != ExplorerActionId::None &&
        uiHit.action != ExplorerActionId::GridArea &&
        uiHit.action != ExplorerActionId::CaptionDrag) {
        app->explorerPressedHit = uiHit;
        app->explorerPressedMiddle = middleClick;
        app->explorerState.pressed = uiHit;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }

    const int hit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
    const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;
    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    if (hit < 0) {
        // Clicking the empty space around the items deselects everything.
        if (!middleClick && !ctrl && !shift && uiHit.action == ExplorerActionId::GridArea) app->clearThumbSelection();
        return;
    }

    const size_t hitIdx = static_cast<size_t>(hit);
    if (middleClick) {
        if (hitIdx < app->thumbFiles.size()) {
            if (app->isThumbDirectory(hitIdx)) {
                app->openNewExplorerTab(app->thumbFiles[hitIdx]);
            } else {
                const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(app->thumbFiles[hitIdx]);
                if (lnk.isShortcut && !lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                    app->openNewExplorerTab(lnk.targetPath);
                }
            }
        }
        return;
    }

    if (ctrl || shift) {
        app->selectThumbnailIndex(hitIdx, false,
                !shift ? SelectMode::Toggle : (ctrl ? SelectMode::AddRange : SelectMode::Range));
        app->lastClickedThumb = static_cast<size_t>(-1);  // Never the first half of a double-click.
        app->pendingDoubleClickOpen = false;
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - app->lastClickTime).count();
    const bool isDoubleClick = (hitIdx == app->lastClickedThumb &&
            elapsedMs >= 0 && elapsedMs <= static_cast<long long>(app->windowHost.doubleClickTimeMs()));

    app->lastClickedThumb = hitIdx;
    app->lastClickTime = now;
    app->selectThumbnailIndex(hitIdx, false);
    app->uiDirty = true;
    app->pendingDoubleClickOpen = isDoubleClick;
}

void onCursorPos(GLFWwindow* window, const double xpos, const double ypos) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    if (app->overlays.dispatchCursorPos(*app, xpos, ypos)) return;

    if (app->thumbnailMode) {
        if (app->searchDragSelecting) {
            if (!app->searchFocused || glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->searchDragSelecting = false;
            } else {
                const size_t pos = searchByteIndexForX(*app, static_cast<float>(xpos));
                if (pos != app->searchInput.caretByte) {
                    app->searchInput.caretByte = pos;
                    app->searchCaretEpoch = std::chrono::steady_clock::now();
                    app->uiDirty = true;
                    app->needsRender = true;
                }
                app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
                return;
            }
        }
        if (app->tabDragging) {
            if (!platform::isPrimaryMouseButtonDown()) {
                app->cancelTabDrag();
                return;
            }
            const float mx = static_cast<float>(xpos);
            const float my = static_cast<float>(ypos);

            // Dragging the only tab moves the whole window; when another Explorer window is open,
            // use our live drag loop so hovering over another window's tab bar snaps it right in!
            if (app->explorerTabs.size() <= 1) {
                if (std::hypot(mx - app->tabDragStartX, my - app->tabDragStartY) > 6.0f) {
                    const int grabX = std::clamp(static_cast<int>(std::lround(app->tabDragStartX)), 12,
                            std::max(12, app->active().viewportWidth - 12));
                    const int grabY = std::clamp(static_cast<int>(std::lround(app->tabDragStartY)), 8, 44);
                    app->cancelTabDrag();
                    if (app->shared != nullptr && app->shared->windows.size() > 1) {
                        app->tearOffDragActive = true;
                        app->tearOffDragGrabX = grabX;
                        app->tearOffDragGrabY = grabY;
                        app->tearOffSourceWindowId = INVALID_WINDOW_ID;
                        app->tearOffLeftSourceTabBar = true;
                        app->tearOffLastWinX = INT32_MIN;
                        app->tearOffLastWinY = INT32_MIN;
                    } else {
                        app->windowHost.beginWindowDrag(app->activeSlot);
                    }
                }
                return;
            }

            const float dpi = std::max(1.0f, app->explorerRegions.dpiScale);
            const UiRect& tb = app->explorerRegions.titleBar;
            // If this tab just snapped in from slightly below/above the tab bar and the cursor
            // moves into the tab bar interior, re-anchor tabDragStartY so entering from an edge
            // never immediately re-triggers tear-off.
            if ((app->tabDragStartY < tb.y0 || app->tabDragStartY > tb.y1) &&
                my >= tb.y0 && my <= tb.y1) {
                app->tabDragStartY = my;
            }
            const float detachPx = std::round(app->tabDragDetachThresholdDip * dpi);
            const float dy = my - app->tabDragStartY;
            const bool movingIntoBar =
                    (app->tabDragStartY > tb.y1 && dy < 0.0f) ||
                    (app->tabDragStartY < tb.y0 && dy > 0.0f);
            const bool pulledOffTabBar =
                    (!movingIntoBar && std::abs(dy) >= detachPx) ||
                    (mx < -detachPx) ||
                    (mx > static_cast<float>(app->active().viewportWidth) + detachPx);
            if (pulledOffTabBar) {
                // Immediately detach & spawn the new window right under the cursor (no preview box!).
                const size_t draggedIdx = app->tabDragIndex;
                app->cancelTabDrag();
                app->detachTabToNewWindow(draggedIdx, mx, my);
                return;
            }

            if (app->tabDragIndex < app->explorerRegions.tabRects.size()) {
                app->tabDragOffsetX = mx - app->tabDragStartX;
                const UiRect& curTabR = app->explorerRegions.tabRects[app->tabDragIndex];
                const float draggedCenter = (curTabR.x0 + curTabR.x1) * 0.5f + app->tabDragOffsetX;
                if (app->tabDragIndex > 0) {
                    const UiRect& leftR = app->explorerRegions.tabRects[app->tabDragIndex - 1];
                    if (draggedCenter < (leftR.x0 + leftR.x1) * 0.5f) {
                        const float pitch = curTabR.x0 - leftR.x0;
                        std::swap(app->explorerTabs[app->tabDragIndex], app->explorerTabs[app->tabDragIndex - 1]);
                        app->tabDragIndex--;
                        app->activeTabIndex = app->tabDragIndex;
                        app->tabDragStartX -= pitch;
                        app->tabDragOffsetX = mx - app->tabDragStartX;
                    }
                }
                if (app->tabDragIndex + 1 < app->explorerTabs.size() &&
                    app->tabDragIndex + 1 < app->explorerRegions.tabRects.size()) {
                    const UiRect& rightR = app->explorerRegions.tabRects[app->tabDragIndex + 1];
                    if (draggedCenter > (rightR.x0 + rightR.x1) * 0.5f) {
                        const float pitch = rightR.x0 - curTabR.x0;
                        std::swap(app->explorerTabs[app->tabDragIndex], app->explorerTabs[app->tabDragIndex + 1]);
                        app->tabDragIndex++;
                        app->activeTabIndex = app->tabDragIndex;
                        app->tabDragStartX += pitch;
                        app->tabDragOffsetX = mx - app->tabDragStartX;
                    }
                }
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Hand);
            app->uiDirty = true;
            app->needsRender = true;
            return;
        }
        if (app->navSplitterDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->navSplitterDragging = false;
                const int savedNavW = app->navPaneWidthDip;
                app->updateFolderSettings([savedNavW](AppSettings& s) { s.navPaneWidthDip = savedNavW; });
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::ResizeEW);
            const float dpi = std::max(1.0f, app->explorerRegions.dpiScale);
            const int newDip = std::clamp(static_cast<int>(std::lround(xpos / dpi)), 140, 520);
            if (newDip != app->navPaneWidthDip) {
                app->navPaneWidthDip = newDip;
                app->prepareExplorerStateAndRegions(app->active().viewportWidth, app->active().viewportHeight);
                app->thumbQueueDirty = true;
                app->thumbGridDirty = true;
                app->uiDirty = true;
                app->needsRender = true;
            }
            return;
        }
        if (app->navScrollbarDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->navScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
            app->scrollNavToThumbTop(static_cast<float>(ypos) - app->navScrollbarDragOffsetY);
            return;
        }
        if (app->gridScrollbarDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->gridScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
            app->scrollGridToThumbTop(static_cast<float>(ypos) - app->gridScrollbarDragOffsetY);
            return;
        }

        const ExplorerHitResult hit = hitTestExplorerUi(
                app->explorerRegions, app->explorerState, static_cast<float>(xpos), static_cast<float>(ypos));
        // When a toolbar dropdown is open, hovering onto another dropdown trigger smoothly switches menus.
        if (app->openDropdown != ExplorerDropdownKind::None) {
            if (hit.action == ExplorerActionId::CmdSortMenu && app->openDropdown != ExplorerDropdownKind::Sort) {
                app->setOpenDropdown(ExplorerDropdownKind::Sort);
            } else if (hit.action == ExplorerActionId::CmdViewMenu && app->openDropdown != ExplorerDropdownKind::View) {
                app->setOpenDropdown(ExplorerDropdownKind::View);
            } else if (hit.action == ExplorerActionId::CmdFilterMenu && app->openDropdown != ExplorerDropdownKind::Filter) {
                app->setOpenDropdown(ExplorerDropdownKind::Filter);
            } else if (hit.action == ExplorerActionId::CmdToolsMenu && app->openDropdown != ExplorerDropdownKind::Tools) {
                app->setOpenDropdown(ExplorerDropdownKind::Tools);
            }
        }
        if (hit.action != app->explorerState.hovered.action ||
            hit.index != app->explorerState.hovered.index ||
            hit.nodeId != app->explorerState.hovered.nodeId) {
            app->explorerState.hovered = hit;
            app->uiDirty = true;
            app->needsRender = true;
        }

        // Update cursor shape: pointing finger on clickable sidebar items, buttons, tabs, breadcrumbs, dropdown items, arrows, and tiles!
        platform::CursorShape desiredCursor = platform::CursorShape::Arrow;
        int hoveredThumbIdx = -1;
        if (hit.action == ExplorerActionId::NavSplitter) {
            desiredCursor = platform::CursorShape::ResizeEW;
        } else if (hit.action == ExplorerActionId::NavScrollbar ||
                   hit.action == ExplorerActionId::GridScrollbar ||
                   hit.action == ExplorerActionId::DropdownBackdrop ||
                   hit.action == ExplorerActionId::DropdownDismiss) {
            desiredCursor = platform::CursorShape::Arrow;
        } else if (hit.action == ExplorerActionId::GridArea) {
            hoveredThumbIdx = app->hitTestThumbnail(static_cast<int>(xpos), static_cast<int>(ypos));
            if (hoveredThumbIdx >= 0) {
                desiredCursor = platform::CursorShape::Hand;
            }
        } else if (hit.action != ExplorerActionId::None &&
                   hit.action != ExplorerActionId::CaptionDrag) {
            desiredCursor = platform::CursorShape::Hand;
        }
        app->updateVideoHoverTarget(hoveredThumbIdx);
        app->windowHost.setCursorShape(app->activeSlot, desiredCursor);
        return;
    }

    if (!app->panningImage) return;
    if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS || !app->isImageZoomed()) {
        app->panningImage = false;
        return;
    }
    int curSX = 0, curSY = 0;
    const bool hasScreen = platform::cursorScreenPos(curSX, curSY);
    const double curX = hasScreen ? static_cast<double>(curSX) : xpos;
    const double curY = hasScreen ? static_cast<double>(curSY) : ypos;
    const double dx = curX - app->panLastCursorX;
    const double dy = curY - app->panLastCursorY;
    app->panLastCursorX = curX;
    app->panLastCursorY = curY;
    if (dx != 0.0 || dy != 0.0) {
        const int fbW = app->active().viewportWidth;
        const int fbH = app->active().viewportHeight;
        int vpLeft = 0, vpTop = 0, vpW = fbW, vpH = fbH;
        app->activeImageViewportSize(fbW, fbH, vpLeft, vpTop, vpW, vpH);
        const int effW = app->effectiveImageWidth();
        const int effH = app->effectiveImageHeight();
        double maxPanX = 0.0;
        double maxPanY = 0.0;
        if (effW > 0 && effH > 0 && vpW > 0 && vpH > 0) {
            const double fitScale = std::min(
                    static_cast<double>(vpW) / static_cast<double>(effW),
                    static_cast<double>(vpH) / static_cast<double>(effH));
            maxPanX = std::max(0.0, (static_cast<double>(effW) * fitScale * app->zoomLevel - static_cast<double>(vpW)) * 0.5);
            maxPanY = std::max(0.0, (static_cast<double>(effH) * fitScale * app->zoomLevel - static_cast<double>(vpH)) * 0.5);
        }

        const double desiredPanX = app->panPxX + dx;
        const double clampedPanX = std::clamp(desiredPanX, -maxPanX, maxPanX);
        const double overflowX = desiredPanX - clampedPanX;

        const double desiredPanY = app->panPxY + dy;
        const double clampedPanY = std::clamp(desiredPanY, -maxPanY, maxPanY);
        const double overflowY = desiredPanY - clampedPanY;

        const bool panned = (clampedPanX != app->panPxX) || (clampedPanY != app->panPxY);
        app->panPxX = clampedPanX;
        app->panPxY = clampedPanY;

        if (!app->useMonitorBackdropWindow()) {
            const int moveWinDx = static_cast<int>(std::lround(overflowX));
            const int moveWinDy = static_cast<int>(std::lround(overflowY));
            if (moveWinDx != 0 || moveWinDy != 0) {
                const WindowRect cur = app->currentWindowRect();
                app->windowHost.setSlotPosition(app->activeSlot, cur.x + moveWinDx, cur.y + moveWinDy);
            }
        }
        if (panned) {
            app->updateSlotLayout(app->active(), fbW, fbH);
            app->needsRender = true;
        }
    }
}

void onScroll(GLFWwindow* window, const double xoffset, const double yoffset) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->transferInProgress ||
        window != app->activeWindow() || yoffset == 0.0) {
        return;
    }
    if (app->overlays.dispatchScroll(*app, xoffset, yoffset)) return;
    app->activeViewMode().onScroll(*app, xoffset, yoffset);
}

void onFramebufferSize(GLFWwindow* window, const int width, const int height) {
    if (width <= 0 || height <= 0) return;
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow()) return;
        app->resizePendingPresent = true;
        app->needsRender = true;
        if (!app->shown) return;
        // Render synchronously on WM_SIZE (Windows coalesces mouse moves during SC_SIZE)
        // so the newly-sized SwapChain is already presented before DWM composites the frame.
        app->renderSlot(app->active());
    }
}

void onWindowRefresh(GLFWwindow* window) {
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow() || !app->shown) return;
        int curW = 0, curH = 0;
        app->windowHost.getClientSize(app->activeSlot, curW, curH);
        // Avoid submitting a duplicate frame immediately after WM_SIZE already presented this size.
        if (!app->needsRender &&
            curW == app->lastPresentedWidth &&
            curH == app->lastPresentedHeight) {
            return;
        }
        app->renderSlot(app->active());
    }
}

void onDrop(GLFWwindow* window, const int pathCount, const char** paths) {
    if (pathCount <= 0 || paths == nullptr || paths[0] == nullptr) return;
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->transferInProgress) return;
        app->enqueueCommand(WindowCommand::dropPath(pathFromUtf8(paths[0])));
    }
}

}  // namespace

void attachViewerGlfwCallbacks(GLFWwindow* window) {
    glfwSetKeyCallback(window, [](GLFWwindow* w, int k, int s, int a, int m) {
        try { onKey(w, k, s, a, m); }
        catch (const std::exception& e) { logError(std::string("onKey exception: ") + e.what()); }
        catch (...) { logError("onKey unknown exception"); }
    });
    glfwSetCharCallback(window, [](GLFWwindow* w, unsigned int cp) {
        try { onChar(w, cp); }
        catch (const std::exception& e) { logError(std::string("onChar exception: ") + e.what()); }
        catch (...) { logError("onChar unknown exception"); }
    });
    glfwSetMouseButtonCallback(window, [](GLFWwindow* w, int b, int a, int m) {
        try { onMouseButton(w, b, a, m); }
        catch (const std::exception& e) { logError(std::string("onMouseButton exception: ") + e.what()); }
        catch (...) { logError("onMouseButton unknown exception"); }
    });
    glfwSetCursorPosCallback(window, [](GLFWwindow* w, double x, double y) {
        try { onCursorPos(w, x, y); }
        catch (const std::exception& e) { logError(std::string("onCursorPos exception: ") + e.what()); }
        catch (...) { logError("onCursorPos unknown exception"); }
    });
    glfwSetCursorEnterCallback(window, [](GLFWwindow* w, int entered) {
        try {
            if (entered == GLFW_FALSE) {
                if (auto* a = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(w)); a != nullptr) {
                    a->stopVideoPreview();
                }
            }
        } catch (...) {}
    });
    glfwSetScrollCallback(window, [](GLFWwindow* w, double x, double y) {
        try { onScroll(w, x, y); }
        catch (const std::exception& e) { logError(std::string("onScroll exception: ") + e.what()); }
        catch (...) { logError("onScroll unknown exception"); }
    });
    glfwSetFramebufferSizeCallback(window, [](GLFWwindow* w, int fw, int fh) {
        try { onFramebufferSize(w, fw, fh); }
        catch (const std::exception& e) { logError(std::string("onFramebufferSize exception: ") + e.what()); }
        catch (...) { logError("onFramebufferSize unknown exception"); }
    });
    glfwSetWindowRefreshCallback(window, [](GLFWwindow* w) {
        try { onWindowRefresh(w); }
        catch (const std::exception& e) { logError(std::string("onWindowRefresh exception: ") + e.what()); }
        catch (...) { logError("onWindowRefresh unknown exception"); }
    });
    glfwSetDropCallback(window, [](GLFWwindow* w, int count, const char** paths) {
        try { onDrop(w, count, paths); }
        catch (const std::exception& e) { logError(std::string("onDrop exception: ") + e.what()); }
        catch (...) { logError("onDrop unknown exception"); }
    });
}
