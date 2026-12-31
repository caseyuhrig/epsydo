#pragma once

#include "explorer/tile_overlays.hpp"
#include "core/favorites.hpp"
#include "core/file_utils.hpp"
#include "media/image_io.hpp"
#include "core/logging.hpp"
#include "platform/platform.hpp"
#include "ui/container_layouts.hpp"
#include "ui/filament_helpers.hpp"
#include "ui/ui_address_bar.hpp"
#include "ui/ui_dropdown_menu.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_scrollbar.hpp"
#include "ui/ui_split_pane.hpp"
#include "ui/ui_status_bar.hpp"
#include "ui/ui_tab_bar.hpp"
#include "ui/ui_toolbar.hpp"
#include "ui/ui_tree_view.hpp"

#include <filament/TextureSampler.h>
#include <filament/VertexBuffer.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace filament {
class Renderer;
class SwapChain;
class View;
}  // namespace filament

// UI shell icon atlas dimensions (<= 255 layers to stay within 8-bit layer limits).
// 24x24 matches Windows 11 Explorer's small tab/sidebar icon variant (1:1 at 150% DPI).
constexpr uint32_t UI_ICON_SLOTS = 255;
constexpr int UI_ICON_TEX_DIM = 24;

// Window sizing & backdrop constants.
constexpr int DEFAULT_WINDOW_WIDTH = 800;
constexpr int DEFAULT_WINDOW_HEIGHT = 600;
constexpr int MIN_WINDOW_SIZE = 64;
constexpr double MAX_FIT_SCREEN_FRACTION = 0.80;
// One extra row below the monitor prevents OS compositors from promoting a monitor-sized
// borderless window into exclusive fullscreen.
constexpr int WINDOW_ROWS_BELOW_MONITOR = 1;

// Dark neutral background shown behind transparent images, letterbox margins, and thumbnail grid.
constexpr float CLEAR_SRGB = 0.08f;
constexpr float CLEAR_LINEAR = 0.007f;

// Thumbnail grid GPU cache sizing & runtime-configurable layout.
// 252 dynamic 512x512 layers keep array depth strictly < 256 (guaranteed on every Vulkan GPU,
// ~355 MB VRAM). When cellSize <= 256, each 512x512 layer packs 2x2 crisp 256x256 mipmapped
// quadrants for 1,008 concurrent GPU thumbnail slots (easily covering a full 4K Compact grid
// plus lookahead); when cellSize > 256, full 512x512 layers provide 252 retina-sharp slots.
// The final 3 reserved layers hold the active hover video/audio preview and reusable placeholders.
constexpr uint32_t THUMB_GPU_LAYERS = 255;
constexpr uint32_t THUMB_DYNAMIC_LAYERS = THUMB_GPU_LAYERS - 3;
constexpr uint32_t THUMB_QUADRANTS_PER_LAYER = 4;
constexpr uint32_t THUMB_DYNAMIC_SLOTS = THUMB_DYNAMIC_LAYERS * THUMB_QUADRANTS_PER_LAYER;  // 1008
constexpr uint32_t THUMB_GPU_SLOTS = THUMB_DYNAMIC_SLOTS;
constexpr uint32_t THUMB_VIDEO_PREVIEW_LAYER = THUMB_GPU_LAYERS - 3;
constexpr uint32_t THUMB_LOADING_LAYER = THUMB_GPU_LAYERS - 2;
constexpr uint32_t THUMB_FAILED_LAYER = THUMB_GPU_LAYERS - 1;
constexpr uint8_t THUMB_TEXTURE_MIP_LEVELS = 4;  // 512, 256, 128, 64 on the GPU array texture
constexpr int THUMB_PACKED_CELL_THRESHOLD = 256;

using WindowId = uint64_t;
constexpr WindowId INVALID_WINDOW_ID = 0;

using WindowRect = platform::Rect;
using PixelRect = platform::PixelRect;

inline void log(const std::string& line) {
    app_log::logInfo(line);
}

inline void logError(const std::string& line) {
    app_log::logError(line);
}

inline filament::TextureSampler thumbArraySampler() {
    filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    return sampler;
}

struct ThumbLayout {
    int cellSize = 216;
    int pageMargin = 1;       // 1px black border around the entire thumbnail screen
    int thumbGap = 1;         // 1px black line between all images
    int thumbBorder = 1;      // 1px selection line around the selected image
    int scrollbarWidth = 8;
    int scrollbarPad = 4;

    int scrollbarSpace() const { return scrollbarWidth + scrollbarPad * 2; }
};

enum class ViewSizeMode {
    Fit80,       // Scale up or down maintaining aspect ratio to fill 80% of monitor (default)
    Fullscreen,  // Monitor-sized borderless fullscreen'ish mode with transparent margins
    Actual,      // Normal 1:1 pixel size (clamped to monitor if larger)
};

enum class WindowCommandKind {
    ShowContextMenu,
    CopyImage,
    CopyPath,
    Rename,
    ToggleThumbnailMode,
    ParentFolder,
    CycleSort,
    ToggleFavorite,
    ToggleFavoritesFilter,
    MoveFavorites,
    CheckDuplicates,
    FindSimilar,
    ToggleInfo,
    Delete,
    ToggleHud,
    ToggleSlideshow,
    ToggleAnimPause,
    StepAnimFrame,
    ResetZoom,
    RotateImage,
    FlipH,
    FlipV,
    ZoomImageAt,
    AdjustThumbSize,
    OpenSelectedThumb,
    ToggleFullscreen,
    ToggleBlackBackground,
    DisplayChanged,
    ThemeChanged,
    ToggleMaximize,
    ToggleExplorerChrome,
    ToggleCaptions,
    ToggleGalleryMode,
    NewTab,
    CloseTab,
    CycleTab,
    NavBack,
    NavForward,
    RefreshFolder,
    DropPath,
    StepFavorite,
    StepImage,
};

struct WindowCommand {
    WindowCommandKind kind;
    int intArg = 0;
    int intArg2 = 0;
    double doubleArg = 0.0;
    double doubleArg2 = 0.0;
    double doubleArg3 = 0.0;
    std::filesystem::path pathArg;

    static WindowCommand simple(const WindowCommandKind k) { return WindowCommand{k}; }
    static WindowCommand withDelta(const WindowCommandKind k, const int delta) {
        WindowCommand c{k};
        c.intArg = delta;
        return c;
    }
    static WindowCommand contextMenu(const int x, const int y) {
        WindowCommand c{WindowCommandKind::ShowContextMenu};
        c.intArg = x;
        c.intArg2 = y;
        return c;
    }
    static WindowCommand zoomAt(const double factor, const double cx, const double cy) {
        WindowCommand c{WindowCommandKind::ZoomImageAt};
        c.doubleArg = factor;
        c.doubleArg2 = cx;
        c.doubleArg3 = cy;
        return c;
    }
    static WindowCommand dropPath(std::filesystem::path p) {
        WindowCommand c{WindowCommandKind::DropPath};
        c.pathArg = std::move(p);
        return c;
    }
};

struct ThumbVertex {
    float x, y, z;
    float r, g, b, a;
    float u, v;
    float layer, textured;
};

inline void configureThumbVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(ThumbVertex, x), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(ThumbVertex, r), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(ThumbVertex, u), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(ThumbVertex, layer), sizeof(ThumbVertex));
}

inline void configureUiVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(UiVertex, x), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(UiVertex, r), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(UiVertex, u), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(UiVertex, mode), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::CUSTOM0, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(UiVertex, halfW), sizeof(UiVertex));
}

struct ThumbGpuSlot {
    bool occupied = false;
    bool packedQuadrant = false;  // false = full 512x512 layer (slot % 4 == 0); true = 256x256 quadrant
    uint64_t folderGeneration = 0;
    size_t fileIndex = 0;
    std::string pathKey;
    int width = 0;
    int height = 0;
    bool bottomIsLight = false;
    bool isFullFrameThumb = false;
    bool fromMediaArt = false;
    bool isMoviePoster = false;
    file_utils::FileStamp fileStamp;
    uint64_t lastUsedTick = 0;

    static uint32_t layerOf(const uint32_t slotIdx) { return slotIdx / THUMB_QUADRANTS_PER_LAYER; }
    static uint32_t quadOf(const uint32_t slotIdx) { return slotIdx % THUMB_QUADRANTS_PER_LAYER; }
    static uint32_t slotOf(const uint32_t layer, const uint32_t quad) {
        return layer * THUMB_QUADRANTS_PER_LAYER + quad;
    }
    static int quadOriginX(const uint32_t quad) { return (quad & 1u) ? 256 : 0; }
    static int quadOriginY(const uint32_t quad) { return (quad & 2u) ? 256 : 0; }
};

struct ThumbTileBox {
    float x = 0.0f;
    float y = 0.0f;   // Content-space top Y (>= 0)
    float w = 1.0f;
    float h = 1.0f;
    int row = 0;
};

struct ThumbRowSpan {
    size_t startIdx = 0;
    size_t endIdx = 0;
    float y0 = 0.0f;
    float y1 = 0.0f;
};

struct ThumbGridMetrics {
    int fbWidth = 1;
    int fbHeight = 1;
    int gridX = 0;
    int gridY = 0;
    int gridW = 1;
    int gridH = 1;
    int cols = 1;
    int rows = 0;
    int visibleRows = 1;
    int stepX = 1;
    int stepY = 1;
    int gridLeft = 0;
    double maxScrollY = 0.0;
    bool galleryMode = false;
    std::vector<ThumbTileBox> tiles;
    std::vector<ThumbRowSpan> rowSpans;

    ThumbTileBox tileAt(const size_t idx, const int cellSize, const int pad) const {
        if (galleryMode && idx < tiles.size()) {
            return tiles[idx];
        }
        const int row = static_cast<int>(idx / static_cast<size_t>(std::max(1, cols)));
        const int col = static_cast<int>(idx % static_cast<size_t>(std::max(1, cols)));
        return {
            static_cast<float>(gridLeft + col * stepX),
            static_cast<float>(pad + row * stepY),
            static_cast<float>(cellSize),
            static_cast<float>(cellSize),
            row
        };
    }

    void rowRange(const int row, const size_t totalFiles, size_t& outStart, size_t& outEnd) const {
        if (galleryMode) {
            if (row >= 0 && static_cast<size_t>(row) < rowSpans.size()) {
                outStart = rowSpans[static_cast<size_t>(row)].startIdx;
                outEnd = std::min(totalFiles, rowSpans[static_cast<size_t>(row)].endIdx);
                return;
            }
            outStart = 0;
            outEnd = 0;
            return;
        }
        outStart = static_cast<size_t>(std::max(0, row)) * static_cast<size_t>(std::max(1, cols));
        outEnd = std::min(totalFiles, outStart + static_cast<size_t>(std::max(1, cols)));
    }

    void visibleRowRange(const double scrollY, const int pad, int& outFirst, int& outLast) const {
        if (rows <= 0) {
            outFirst = 0;
            outLast = -1;
            return;
        }
        if (galleryMode && !rowSpans.empty()) {
            const float viewTop = static_cast<float>(scrollY);
            const float viewBot = static_cast<float>(scrollY) + static_cast<float>(gridH);
            auto itFirst = std::lower_bound(
                    rowSpans.begin(), rowSpans.end(), viewTop,
                    [](const ThumbRowSpan& s, const float y) { return s.y1 < y; });
            const int first = (itFirst == rowSpans.end())
                    ? std::max(0, rows - 1)
                    : static_cast<int>(std::distance(rowSpans.begin(), itFirst));
            int last = first;
            while (last + 1 < rows && rowSpans[static_cast<size_t>(last + 1)].y0 <= viewBot) {
                last++;
            }
            outFirst = std::clamp(first, 0, rows - 1);
            outLast = std::clamp(last, outFirst, rows - 1);
            return;
        }
        outFirst = std::clamp(static_cast<int>((scrollY - pad) / std::max(1, stepY)), 0, rows - 1);
        outLast = std::clamp(static_cast<int>((scrollY + gridH - pad) / std::max(1, stepY)), outFirst, rows - 1);
    }
};

struct ExplorerTabView {
    std::string title;
    std::filesystem::path directory;
    int iconLayer = -1;
    bool active = false;
};

class ExplorerTabModel final : public IUiTabModel {
public:
    std::vector<ExplorerTabView> items;

    size_t tabCount() const override { return items.size(); }
    const std::string& tabTitle(const size_t index) const override { return items[index].title; }
    int tabIconLayer(const size_t index) const override { return items[index].iconLayer; }
    bool tabActive(const size_t index) const override { return items[index].active; }
};

using ExplorerNavRow = UiTreeRow;

enum class ExplorerDropdownKind {
    None,
    Sort,
    View,
    Filter,
    Tools,
};

enum class ExplorerFilterType {
    All,
    Images,
    Videos,
    Animated,
    Folders,
};

enum class ExplorerOrientationFilter {
    Any,
    Landscape,
    Portrait,
    Square,
};

enum class ExplorerMenuAction {
    None,
    SortLastModified,
    SortName,
    SortAscending,
    SortDescending,
    ViewGridUniform,
    ViewGalleryJustified,
    SizeExtraLarge,
    SizeLarge,
    SizeMedium,
    SizeSmall,
    SizeCompact,
    ToggleFilenames,
    ToggleOnlineMediaArt,
    ToggleMoviePosters,
    ConfigureTmdbApiKey,
    ToggleFavoritesOnly,
    ToggleMinimalMode,
    FilterTypeAll,
    FilterTypeImages,
    FilterTypeVideos,
    FilterTypeAnimated,
    FilterTypeFolders,
    FilterOrientAny,
    FilterOrientLandscape,
    FilterOrientPortrait,
    FilterOrientSquare,
    FilterClearAll,
    ToolExactDuplicates,
    ToolFindSimilar,
    ToolMoveFavorites,
};

enum class ExplorerActionId {
    None,
    TabSelect,
    TabClose,
    TabNew,
    CaptionMinimize,
    CaptionMaximize,
    CaptionClose,
    NavBack,
    NavForward,
    NavUp,
    NavRefresh,
    BreadcrumbClick,
    SearchBoxClick,
    SearchClear,
    CmdNewFolder,
    CmdRename,
    CmdDelete,
    CmdSortMenu,
    CmdViewMenu,
    CmdFilterMenu,
    CmdToolsMenu,
    CmdThumbSmaller,
    CmdThumbLarger,
    CmdToggleChrome,
    NavTreeToggleExpand,
    NavTreeActivate,
    NavScrollbar,
    GridScrollbar,
    NavSplitter,
    CaptionDrag,
    GridArea,
};

struct ExplorerHitResult {
    ExplorerActionId action = ExplorerActionId::None;
    int index = -1;       // Tab index, breadcrumb index, or nav row index
    uint64_t nodeId = 0;  // For nav tree rows
    UiScrollbarPart scrollbarPart = UiScrollbarPart::None;

    bool operator==(const ExplorerHitResult&) const = default;
};

// Non-owning handles to the reusable UiControl tree owned by UiWindow::rootControl.
struct ExplorerControls {
    UiTabBar* tabBar = nullptr;
    UiAddressBar* addressBar = nullptr;
    UiToolbar* commandToolbar = nullptr;
    UiSplitPane* bodySplit = nullptr;
    UiTreeView* navTree = nullptr;
    UiControl* gridArea = nullptr;
    UiScrollbar* gridScrollbar = nullptr;
    UiStatusBar* statusBar = nullptr;
};

struct ExplorerTab {
    std::filesystem::path directory;
    std::vector<std::filesystem::path> backHistory;
    std::vector<std::filesystem::path> forwardHistory;
    std::filesystem::path selectedPath;
    double scrollY = 0.0;
    bool favoritesOnly = false;
};

struct ExplorerNavNode {
    platform::NavNode node;
    int depth = 0;
    bool expanded = false;
    bool childrenLoaded = false;
    std::vector<ExplorerNavNode> children;
};
using NavTreeItem = ExplorerNavNode;

struct WindowSlot {
    int index = 0;
    GLFWwindow* window = nullptr;
    filament::SwapChain* swapChain = nullptr;
    filament::Renderer* renderer = nullptr;
    filament::View* view = nullptr;
    int viewportWidth = 0;
    int viewportHeight = 0;
    int swapChainWidth = 0;
    int swapChainHeight = 0;
};

struct MonitorBounds {
    int x = 0;
    int y = 0;
    int width = 1920;
    int height = 1080;
};

inline platform::Rect toPlatformRect(const MonitorBounds& m) {
    return {m.x, m.y, m.width, m.height};
}

inline std::filesystem::path stripTrailingSeparators(const std::filesystem::path& input) {
    std::string raw = utf8FromPath(input);
    while (raw.size() > 1 && (raw.back() == '\\' || raw.back() == '/')) {
        // Keep drive roots like "C:\" intact.
        if (raw.size() == 3 && raw[1] == ':') break;
        raw.pop_back();
    }
    return pathFromUtf8(raw);
}

inline bool pathsEqual(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    return FavoritesStore::normalizeKey(a) == FavoritesStore::normalizeKey(b);
}

inline std::string formatBytes(const uint64_t bytes) {
    char buf[64];
    const double b = static_cast<double>(bytes);
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        std::snprintf(buf, sizeof buf, "%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ull * 1024ull) {
        std::snprintf(buf, sizeof buf, "%.2f MB", b / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        std::snprintf(buf, sizeof buf, "%.1f KB", b / 1024.0);
    } else {
        std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

inline uint32_t mipLevelsFor(const int width, const int height) {
    uint32_t levels = 1;
    int extent = std::max(width, height);
    while (extent > 1) {
        extent >>= 1;
        levels++;
    }
    return levels;
}

inline bool copyImageToClipboard(GLFWwindow* window, const std::filesystem::path& filePath) {
    LoadedImage image = decodeImageFile(filePath);
    if (image.pixels == nullptr || image.width <= 0 || image.height <= 0) {
        log(image.error);
        return false;
    }
    return platform::copyRgbaImageToClipboard(window, image.pixels, image.width, image.height);
}

inline std::vector<uint8_t> renderEmptyFolderCardRgba(const int width, const int height) {
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 255);
    for (int y = 0; y < height; y++) {
        const bool isBorderY = (y == 0 || y == height - 1);
        for (int x = 0; x < width; x++) {
            const bool isBorder = isBorderY || x == 0 || x == width - 1;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = isBorder ? 52 : 20;
            rgba[o + 1] = isBorder ? 54 : 20;
            rgba[o + 2] = isBorder ? 60 : 22;
            rgba[o + 3] = 255;
        }
    }
    platform::drawCenteredTextOnRgba(
            rgba.data(), width, height,
            24, height / 2 - 36, width - 24, height / 2 + 2,
            "No images in this folder", 26, true, 236, 239, 244, false);
    platform::drawCenteredTextOnRgba(
            rgba.data(), width, height,
            24, height / 2 + 8, width - 24, height / 2 + 40,
            "Drop an image or folder, press Backspace to go up, or Q to close",
            15, false, 152, 158, 168, false);
    return rgba;
}

inline MonitorBounds boundsOfMonitor(GLFWmonitor* monitor) {
    MonitorBounds bounds;
    if (monitor == nullptr) return bounds;
    glfwGetMonitorPos(monitor, &bounds.x, &bounds.y);
    if (const GLFWvidmode* mode = glfwGetVideoMode(monitor)) {
        bounds.width = mode->width;
        bounds.height = mode->height;
    }
    return bounds;
}

inline MonitorBounds monitorForWindow(GLFWwindow* window) {
    if (window != nullptr) {
        int wx = 0, wy = 0, ww = 0, wh = 0;
        glfwGetWindowPos(window, &wx, &wy);
        glfwGetWindowSize(window, &ww, &wh);
        const int cx = wx + ww / 2;
        const int cy = wy + wh / 2;

        int count = 0;
        GLFWmonitor** monitors = glfwGetMonitors(&count);
        for (int i = 0; i < count; i++) {
            const MonitorBounds bounds = boundsOfMonitor(monitors[i]);
            if (cx >= bounds.x && cx < bounds.x + bounds.width &&
                cy >= bounds.y && cy < bounds.y + bounds.height) {
                return bounds;
            }
        }
    }
    return boundsOfMonitor(glfwGetPrimaryMonitor());
}

// Sizes a window to contentWidth x contentHeight (clamped to 80% if larger), centered on monitor.
inline WindowRect centeredWindowRect(const int contentWidth, const int contentHeight, const MonitorBounds& monitor) {
    int targetWidth = contentWidth;
    int targetHeight = contentHeight;
    if (contentWidth > monitor.width || contentHeight > monitor.height) {
        const double maxWidth = monitor.width * MAX_FIT_SCREEN_FRACTION;
        const double maxHeight = monitor.height * MAX_FIT_SCREEN_FRACTION;
        const double scale = std::min(maxWidth / contentWidth, maxHeight / contentHeight);
        targetWidth = static_cast<int>(std::lround(contentWidth * scale));
        targetHeight = static_cast<int>(std::lround(contentHeight * scale));
    }
    targetWidth = std::max(MIN_WINDOW_SIZE, targetWidth);
    targetHeight = std::max(MIN_WINDOW_SIZE, targetHeight);

    WindowRect rect;
    rect.width = targetWidth;
    rect.height = targetHeight;
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}

// Sizes the image window according to ViewSizeMode:
//   Fit80  - scales up or down preserving aspect ratio to fill 80% of the monitor
//   Actual - 1:1 native pixel size (scaled down only if larger than the monitor)
inline WindowRect windowRectForImage(
        const int contentWidth, const int contentHeight,
        const MonitorBounds& monitor, const ViewSizeMode mode) {
    const int safeW = std::max(1, contentWidth);
    const int safeH = std::max(1, contentHeight);
    int targetWidth = safeW;
    int targetHeight = safeH;

    if (mode == ViewSizeMode::Fit80) {
        const double maxWidth = monitor.width * MAX_FIT_SCREEN_FRACTION;
        const double maxHeight = monitor.height * MAX_FIT_SCREEN_FRACTION;
        const double scale = std::min(maxWidth / safeW, maxHeight / safeH);
        targetWidth = static_cast<int>(std::lround(safeW * scale));
        targetHeight = static_cast<int>(std::lround(safeH * scale));
    } else if (safeW > monitor.width || safeH > monitor.height) {
        const double scale = std::min(
                static_cast<double>(monitor.width) / safeW,
                static_cast<double>(monitor.height) / safeH);
        targetWidth = static_cast<int>(std::lround(safeW * scale));
        targetHeight = static_cast<int>(std::lround(safeH * scale));
    }

    targetWidth = std::max(MIN_WINDOW_SIZE, targetWidth);
    targetHeight = std::max(MIN_WINDOW_SIZE, targetHeight);

    WindowRect rect;
    rect.width = targetWidth;
    rect.height = targetHeight;
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}

inline WindowRect centeredThumbWindowRect(
        const size_t itemCount, const MonitorBounds& monitor, const ThumbLayout& layout) {
    const int maxW = std::max(MIN_WINDOW_SIZE, static_cast<int>(std::lround(monitor.width * MAX_FIT_SCREEN_FRACTION)));
    const int maxH = std::max(MIN_WINDOW_SIZE, static_cast<int>(std::lround(monitor.height * MAX_FIT_SCREEN_FRACTION)));
    if (itemCount == 0) {
        return centeredWindowRect(DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT, monitor);
    }

    const int stepX = std::max(1, layout.cellSize + layout.thumbGap);
    const int stepY = std::max(1, layout.cellSize + layout.thumbGap);
    const int maxCols = std::max(1, (maxW - 2 * layout.pageMargin + layout.thumbGap) / stepX);
    const int maxRows = std::max(1, (maxH - 2 * layout.pageMargin + layout.thumbGap) / stepY);
    const size_t maxCapacity = static_cast<size_t>(maxCols) * static_cast<size_t>(maxRows);

    if (itemCount > maxCapacity) {
        const int scrollCols = std::max(
                1, (maxW - 2 * layout.pageMargin - layout.scrollbarSpace() + layout.thumbGap) / stepX);
        WindowRect rect;
        rect.width = std::clamp(
                2 * layout.pageMargin + scrollCols * layout.cellSize + (scrollCols - 1) * layout.thumbGap + layout.scrollbarSpace(),
                MIN_WINDOW_SIZE, maxW);
        rect.height = std::clamp(
                2 * layout.pageMargin + maxRows * layout.cellSize + (maxRows - 1) * layout.thumbGap,
                MIN_WINDOW_SIZE, maxH);
        rect.x = monitor.x + (monitor.width - rect.width) / 2;
        rect.y = monitor.y + (monitor.height - rect.height) / 2;
        return rect;
    }

    // Pick a (cols, rows) grid that fits without scrolling, closely matches the monitor's aspect ratio,
    // and minimizes empty trailing slots.
    const double targetAspect = static_cast<double>(std::max(1, monitor.width))
            / static_cast<double>(std::max(1, monitor.height));
    const int upperCols = std::min(maxCols, static_cast<int>(itemCount));
    int bestCols = upperCols;
    int bestRows = 1;
    double bestScore = 1e9;

    for (int cols = 1; cols <= upperCols; cols++) {
        const int rows = static_cast<int>((itemCount + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols));
        if (rows > maxRows) continue;

        const int winW = 2 * layout.pageMargin + cols * layout.cellSize + (cols - 1) * layout.thumbGap;
        const int winH = 2 * layout.pageMargin + rows * layout.cellSize + (rows - 1) * layout.thumbGap;
        if (winW > maxW || winH > maxH) continue;

        const double aspect = static_cast<double>(winW) / static_cast<double>(winH);
        const double aspectPenalty = std::abs(std::log(aspect / targetAspect));
        const size_t capacity = static_cast<size_t>(cols) * static_cast<size_t>(rows);
        const double wastePenalty = static_cast<double>(capacity - itemCount) / static_cast<double>(capacity);
        const double score = aspectPenalty + 1.2 * wastePenalty;

        if (score < bestScore) {
            bestScore = score;
            bestCols = cols;
            bestRows = rows;
        }
    }

    WindowRect rect;
    rect.width = std::clamp(2 * layout.pageMargin + bestCols * layout.cellSize + (bestCols - 1) * layout.thumbGap,
            MIN_WINDOW_SIZE, maxW);
    rect.height = std::clamp(2 * layout.pageMargin + bestRows * layout.cellSize + (bestRows - 1) * layout.thumbGap,
            MIN_WINDOW_SIZE, maxH);
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}
