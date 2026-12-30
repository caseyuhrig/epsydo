#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace platform {

struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct PixelRect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool valid() const { return right > left && bottom > top; }
    bool operator==(const PixelRect&) const = default;
};

struct FileTimes {
    bool valid = false;
    uint64_t sizeBytes = 0;
    uint64_t lastWriteTicks = 0;
    uint64_t creationTicks = 0;
    std::string modifiedLocalText;
    std::string createdLocalText;
};

enum class MoveFileOutcome {
    Moved,
    Missing,
    Cancelled,
    Failed,
};

struct MoveProgressCallbacks {
    const std::atomic<bool>* cancelRequested = nullptr;
    std::atomic<int>* subProgress0To1000 = nullptr;
};

enum class MenuAction {
    None,
    CopyFilename,
    CopyPath,
    CopyImage,
    OpenFolder,
    OpenInNewWindow,
    OpenInNewTab,
    Rename,
    ImageInfo,
    Delete,
    CheckDuplicates,
    ToggleFavorite,
    PrevFavorite,
    NextFavorite,
    MoveFavorites,
    FavoritesFilter,
    Thumbnails,
    ToggleMinimalMode,
    ToggleFilenames,
    ParentFolder,
    SizeFit80,
    SizeFullscreen,
    SizeActual,
    ResetZoom,
    RotateCW,
    RotateCCW,
    FlipHorizontal,
    FlipVertical,
    BlackBackground,
    ToggleHud,
    AnimPlayPause,
    SlideshowToggle,
    SlideshowInterval2s,
    SlideshowInterval4s,
    SlideshowInterval6s,
    SlideshowInterval10s,
    SlideshowShuffle,
    SortLastModified,
    SortName,
    SortAscending,
    SortDescending,
    Quit,
};

struct ContextMenuState {
    bool hasItem = false;
    size_t selectedCount = 0;  // More than 1 when the menu is for several items.
    bool hasImage = false;
    bool infoOpen = false;
    bool isFavorite = false;
    bool hasFolderFavorites = false;
    bool favoritesFilterActive = false;
    bool hasThumbItems = false;
    bool hasFolderImages = false;
    bool canCheckDuplicates = false;
    bool thumbnailMode = false;
    bool minimalMode = false;
    bool showFilenames = true;
    bool hasParentFolder = false;
    bool blackBackgroundEnabled = false;
    bool blackBackgroundChecked = false;
    bool isZoomed = false;
    bool canTransform = false;
    bool hudPinned = false;
    bool isAnimated = false;
    bool animPaused = false;
    bool slideshowActive = false;
    int slideshowIntervalMs = 4000;
    bool slideshowShuffle = false;
    int activeSizeMode = 0;  // 0 = Fit80, 1 = Fullscreen, 2 = Actual
    int activeSortMode = 0;  // 0 = LastModified, 1 = Name
    bool sortAscending = false;
};

struct FolderContextMenuState {
    bool canRename = false;
    bool canDelete = false;
    size_t selectedCount = 0;  // More than 1 when several items are selected.
};

enum class CursorShape {
    Arrow,
    Hand,
    ResizeEW,
};

enum class ChromeHit {
    Client,
    Caption,
    ResizeLeft,
    ResizeRight,
    ResizeTop,
    ResizeBottom,
    ResizeTopLeft,
    ResizeTopRight,
    ResizeBottomLeft,
    ResizeBottomRight,
};

struct SystemThemeInfo {
    bool darkMode = true;
    bool accentOnBorder = false;
    uint8_t accentR = 0;
    uint8_t accentG = 120;
    uint8_t accentB = 212;
};

struct RgbaBitmap {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
    bool isThumbnail = false;  // True when OS returned a real thumbnail preview (not a fallback file/app icon)
};

struct NavNode {
    uint64_t id = 0;
    std::string label;
    std::filesystem::path fsPath;   // Non-empty when navigable directly inside Explorer View
    std::string iconKey;            // Cache key for extracted icon RGBA
    std::vector<uint8_t> opaqueId;  // Opaque OS handle (serialized Shell PIDL on Windows)
    bool isPinned = false;
    bool isVirtualLink = false;
    bool hasChildren = false;
    bool isHomeRoot = false;
};

struct WindowHostCallbacks {
    std::function<bool()> isMonitorBackdropActive;
    std::function<bool()> isThumbnailMode;
    std::function<bool()> isImageZoomed;
    std::function<bool()> isTransferInProgress;
    std::function<ChromeHit(int clientX, int clientY)> hitTestExplorerChrome;
    std::function<void()> onCloseRequested;
    std::function<void(int screenX, int screenY)> onContextMenuRequested;
    std::function<void()> onParentFolderRequested;
    std::function<void()> onForwardNavRequested;
    std::function<void()> onNeedRender;
    std::function<void()> onDisplayChanged;
    std::function<void()> onThemeChanged;
    std::function<void(bool focused)> onFocusChanged;
    std::function<void()> onCaptionDoubleClick;
    std::function<void(bool isFinal)> onLiveResizeTick;
};

// --- Paths, Arguments, Console, & Crash Handling ---
std::filesystem::path epsydoHomeDir();
std::filesystem::path epsydoLogDir();
std::filesystem::path userHomeDir();
// Windows and installed-program folders, which epsydo should never offer to delete.
std::vector<std::filesystem::path> systemDirs();
std::filesystem::path defaultUiFontPath();
std::filesystem::path defaultUiBoldFontPath();
std::filesystem::path defaultUiIconFontPath();
std::vector<std::filesystem::path> defaultUiFallbackFontPaths();
std::vector<std::string> commandLineArgs(int argc, char** argv);
uint32_t currentProcessId();
uint32_t currentThreadId();
void setCurrentThreadLowPriority();
std::string formatLocalTimestamp(bool filenameSafe = false);

struct CrashContext {
    std::string reason;
    std::string details;
    std::filesystem::path dumpPath;
};

void initConsoleState();
void installCrashHandlers(
        const std::filesystem::path& stderrLogPath,
        const std::filesystem::path& crashDir,
        void (*onFatalCrash)(const CrashContext&));
std::string readCapturedStderr(const std::filesystem::path& stderrLogPath);
std::string finishStderrCapture(const std::filesystem::path& stderrLogPath);
std::string captureCurrentStackTrace(int skipFrames = 1);
std::filesystem::path writeCrashMiniDump(const std::filesystem::path& crashDir, const std::string& baseName);

// Normalizes internal newlines to the platform convention (CRLF on Windows, LF on POSIX)
// and guarantees a trailing newline when writing to a console. Returns false if no console is attached.
bool writeConsole(const std::string& text);
void showMessageDialog(GLFWwindow* ownerWindow, const std::string& title, const std::string& message, bool isError);

// --- System & Filesystem Utilities ---
SystemThemeInfo querySystemThemeInfo();
Rect monitorBoundsAtCursor();
Rect monitorWorkAreaAtCursor();
Rect monitorWorkAreaAtPoint(int screenX, int screenY);
bool cursorScreenPos(int& outX, int& outY);
bool isPrimaryMouseButtonDown();
bool isControlKeyDown();
bool isHiddenDirectory(const std::filesystem::path& dirPath);
bool isHiddenFile(const std::filesystem::path& filePath);
bool replaceFileAtomic(const std::filesystem::path& tempPath, const std::filesystem::path& targetPath);
FileTimes queryFileTimes(const std::filesystem::path& filePath);
std::string utf16BytesToUtf8(const uint8_t* data, size_t byteLen, bool littleEndian);
int caseInsensitiveCompare(const std::string& a, const std::string& b);

enum class ToastSoundKind {
    Info,
    Positive,
    Warning,
    Danger,
    Custom,
};

void playToastSound(ToastSoundKind kind);

// --- Clipboard, Shell, & File Operations ---
bool copyTextToClipboard(GLFWwindow* window, const std::string& utf8Text);
bool copyRgbaImageToClipboard(GLFWwindow* window, const uint8_t* rgba, int width, int height);
void revealInFileManager(const std::filesystem::path& filePath);
bool openFileWithDefaultApp(const std::filesystem::path& filePath);

struct ShellShortcutInfo {
    bool isShortcut = false;
    bool hasTargetPath = false;
    bool targetExists = false;
    bool targetIsDirectory = false;
    bool hasArguments = false;
    std::filesystem::path targetPath;
};

ShellShortcutInfo resolveShellShortcut(const std::filesystem::path& filePath);
std::optional<std::filesystem::path> createNewSubfolder(const std::filesystem::path& parentDir);
enum class ShellThumbMode {
    Default,          // SIIGBF_RESIZETOFIT -> icon fallback
    PreferThumbnail,  // SIIGBF_THUMBNAILONLY -> icon fallback
    CacheOnly,        // SIIGBF_THUMBNAILONLY | SIIGBF_INCACHEONLY (instant check; no icon fallback)
    IconOnly,         // SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK (crisp full-size Shell icon)
};

struct ShellThumbResult {
    RgbaBitmap bitmap;
    bool timedOut = false;
};

ShellThumbResult extractFileThumbnailRgbaEx(
        const std::filesystem::path& filePath,
        int maxDim,
        ShellThumbMode mode = ShellThumbMode::Default,
        int timeoutMs = 2500,
        const std::function<bool()>& isCancelled = {});
RgbaBitmap extractFileTypeIconRgba(
        const std::filesystem::path& filePath, bool isDirectory, int maxDim);

struct PathIconResult {
    RgbaBitmap bitmap;
    bool isCustom = false;  // True when path has a user-set or special OS icon (e.g. desktop.ini, Downloads, custom .lnk/.exe)
};

// Unified OS icon lookup for any file or folder path: checks for a custom/user-set OS icon first
// (marking isCustom = true), falling back to the generic file-type or folder icon.
PathIconResult extractPathIconRgba(
        const std::filesystem::path& filePath, bool isDirectory, int maxDim);
RgbaBitmap renderPdfFirstPageRgba(
        const std::filesystem::path& pdfPath,
        int maxDim,
        int timeoutMs = 15000,
        const std::function<bool()>& isCancelled = {});

std::vector<NavNode> loadRootNavNodes();
std::vector<NavNode> loadChildNavNodes(const NavNode& parent);
bool activateVirtualNavNode(const NavNode& node);
RgbaBitmap extractNavNodeIconRgba(const NavNode& node, int iconPx);
std::optional<std::filesystem::path> pickFolderDialog(
        GLFWwindow* ownerWindow, const std::string& title, const std::string& okButtonLabel);

enum class DeleteMode {
    RecycleBin,  // Never deletes for good, unless the user agrees to a Windows warning.
    Permanent,   // Only use this after the user has agreed to it.
};

enum class DeleteOutcome {
    Deleted,       // Recycled, deleted for good, or already gone.
    NoRecycleBin,  // Windows would have deleted it for good, so it was left alone.
    Failed,
};

struct DeleteCallbacks {
    const std::atomic<bool>* cancelRequested = nullptr;
    std::function<void(size_t index, const std::filesystem::path& path)> onItemStarting;
    std::function<void(size_t index, const std::filesystem::path& path, DeleteOutcome outcome, const std::string& error)> onItemFinished;
};

MoveFileOutcome moveFilePreservingTimestamps(
        const std::filesystem::path& src,
        const std::filesystem::path& destDir,
        std::filesystem::path& finalDest,
        std::string& errorOut,
        MoveProgressCallbacks* progress = nullptr);
// Deletes files and folders, and reports each one through callbacks. Items are not reported after a cancel.
// A symlink or junction is deleted itself; what it points to is not touched.
void deleteFiles(
        GLFWwindow* ownerWindow,
        const std::vector<std::filesystem::path>& filePaths,
        DeleteMode mode,
        const DeleteCallbacks& callbacks);
std::optional<std::array<uint8_t, 32>> computeFileSha256(
        const std::filesystem::path& filePath,
        const std::atomic<bool>* cancelFlag = nullptr,
        std::atomic<int>* subProgress0To1000 = nullptr);

// --- 2D Text Rendering onto RGBA Buffers ---
void drawCenteredTextOnRgba(
        uint8_t* rgba, int imgWidth, int imgHeight,
        int rectLeft, int rectTop, int rectRight, int rectBottom,
        const std::string& utf8Text, int pixelHeight, bool bold,
        uint8_t r, uint8_t g, uint8_t b, bool wordWrap);

// --- Lightweight HTTPS/HTTP Client (for opt-in background media artwork lookups) ---
struct HttpResponse {
    int statusCode = 0;
    std::vector<uint8_t> body;

    bool ok() const { return statusCode >= 200 && statusCode < 300; }
};

HttpResponse httpGet(
        const std::string& url,
        int timeoutMs = 8000,
        const std::vector<std::pair<std::string, std::string>>& headers = {},
        const std::function<bool()>& isCancelled = {});

// --- Native Window Host (Borderless Frame, VBlank, Cursor Auto-Hide, Menus & Dialogs) ---
class WindowHost {
public:
    WindowHost();
    ~WindowHost();

    WindowHost(const WindowHost&) = delete;
    WindowHost& operator=(const WindowHost&) = delete;

    void initOwner(const Rect& initialRect, WindowHostCallbacks callbacks);
    void attachSlot(int slotIndex, GLFWwindow* window);
    void detachAndDestroy();

    void* nativeSwapChainHandle(GLFWwindow* window) const;
    void setTitle(const std::string& utf8Title);
    // Updates the window/taskbar icon when path has a custom OS icon; otherwise restores the default app icon.
    void setWindowIconForPath(const std::filesystem::path& path, bool isDirectory);
    void getClientSize(int slotIndex, int& width, int& height) const;
    bool matchesWindowRect(int slotIndex, const Rect& rect) const;
    bool moveAndResizeSlot(int slotIndex, const Rect& rect, bool isHidden, bool& suppressResizeFlag);
    void applyClipRegion(int slotIndex, const PixelRect& rect, bool redraw);
    void clearClipRegion(int slotIndex, bool redraw);
    bool hasClipRegion(int slotIndex) const;
    PixelRect clipRegion(int slotIndex) const;

    void waitVBlank() const;
    void revealFirstWindow(int slotIndex);
    void swapVisibleSlots(int frontSlot, int backSlot);
    void hideAllSlots();
    void focusSlot(int slotIndex);
    void setRoundedCorners(int slotIndex, bool rounded);
    void minimizeWindow();
    float windowDpiScale(int slotIndex) const;
    Rect monitorWorkAreaForSlot(int slotIndex) const;
    int doubleClickTimeMs() const;

    void setContextMenuOpen(bool open);
    void setCursorShape(int activeSlot, CursorShape shape);
    void resetCursorIdle(int activeSlot, bool unhide = true);
    void updateCursorAutoHide(int activeSlot, bool allowHide);

    bool screenToClient(int slotIndex, int screenX, int screenY, int& clientX, int& clientY) const;
    bool clientToScreen(int slotIndex, int clientX, int clientY, int& screenX, int& screenY) const;
    void setMouseCapture(int slotIndex, bool capture);
    void setSlotPosition(int slotIndex, int x, int y);
    void beginWindowDrag(int slotIndex);
    bool isSlotTopmostAtScreenPoint(int slotIndex, int screenX, int screenY) const;

    // Walks OS window Z-order at (screenX, screenY), ignoring excludeHost, and returns the
    // index into candidates if one of our windows is topmost under the cursor (or -1 if occluded).
    static int findTopmostHostAtPoint(
            const std::vector<const WindowHost*>& candidates,
            const WindowHost* excludeHost,
            int screenX, int screenY);
    MenuAction showContextMenu(int activeSlot, int screenX, int screenY, const ContextMenuState& state);
    MenuAction showFolderContextMenu(int activeSlot, int screenX, int screenY, const FolderContextMenuState& state);

    bool isMetadataWindowOpen() const;
    void openMetadataWindow(const Rect& monitorRect, const std::string& title, const std::string& text);
    void updateMetadataWindow(const std::string& title, const std::string& text);
    void closeMetadataWindow(int activeSlotToFocus);

    void openProgressDialog(const Rect& monitorRect, const std::string& title, size_t totalSteps,
                            std::atomic<bool>& cancelFlag);
    void updateProgressDialog(const std::string& statusText, int pos0ToTotalTimes1000);
    void bringProgressDialogToFront();
    void closeProgressDialog();
    void pumpDialogEvents(int waitMs);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace platform
