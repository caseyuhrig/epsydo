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
    Quit,
};

struct ContextMenuState {
    bool hasItem = false;
    bool hasImage = false;
    bool infoOpen = false;
    bool isFavorite = false;
    bool hasFolderFavorites = false;
    bool favoritesFilterActive = false;
    bool hasThumbItems = false;
    bool hasFolderImages = false;
    bool canCheckDuplicates = false;
    bool thumbnailMode = false;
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
};

struct WindowHostCallbacks {
    std::function<bool()> isMonitorBackdropActive;
    std::function<bool()> isThumbnailMode;
    std::function<bool()> isImageZoomed;
    std::function<bool()> isTransferInProgress;
    std::function<int(int clientX, int clientY)> hitTestThumbnail;
    std::function<void()> onCloseRequested;
    std::function<void(int screenX, int screenY)> onContextMenuRequested;
    std::function<void()> onParentFolderRequested;
    std::function<void()> onNeedRender;
    std::function<void()> onDisplayChanged;
};

// --- Paths, Arguments, Console, & Crash Handling ---
std::filesystem::path epsydoHomeDir();
std::filesystem::path epsydoLogDir();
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
std::string toPlatformLineEndings(const std::string& text);
bool writeConsole(const std::string& text);
void showMessageDialog(GLFWwindow* ownerWindow, const std::string& title, const std::string& message, bool isError);
bool showConfirmYesNoDialog(GLFWwindow* ownerWindow, const std::string& title, const std::string& message);

// --- System & Filesystem Utilities ---
bool isSystemDarkMode();
bool isHiddenDirectory(const std::filesystem::path& dirPath);
bool replaceFileAtomic(const std::filesystem::path& tempPath, const std::filesystem::path& targetPath);
FileTimes queryFileTimes(const std::filesystem::path& filePath);
std::string utf16BytesToUtf8(const uint8_t* data, size_t byteLen, bool littleEndian);
int caseInsensitiveCompare(const std::string& a, const std::string& b);

// --- Clipboard, Shell, & File Operations ---
bool copyTextToClipboard(GLFWwindow* window, const std::string& utf8Text);
bool copyRgbaImageToClipboard(GLFWwindow* window, const uint8_t* rgba, int width, int height);
void revealInFileManager(const std::filesystem::path& filePath);
std::optional<std::filesystem::path> pickFolderDialog(
        GLFWwindow* ownerWindow, const std::string& title, const std::string& okButtonLabel);
std::optional<std::string> promptTextDialog(
        GLFWwindow* ownerWindow, const std::string& title, const std::string& label,
        const std::string& initialText, bool selectStemOnly);

struct BatchRecycleCallbacks {
    const std::atomic<bool>* cancelRequested = nullptr;
    std::function<void(size_t index, const std::filesystem::path& path)> onItemStarting;
    std::function<void(size_t index, const std::filesystem::path& path, bool succeeded, const std::string& error)> onItemFinished;
};

MoveFileOutcome moveFilePreservingTimestamps(
        const std::filesystem::path& src,
        const std::filesystem::path& destDir,
        std::filesystem::path& finalDest,
        std::string& errorOut,
        MoveProgressCallbacks* progress = nullptr);
bool recycleFileToTrash(GLFWwindow* ownerWindow, const std::filesystem::path& filePath, std::string& errorOut);
void recycleFilesToTrash(
        GLFWwindow* ownerWindow,
        const std::vector<std::filesystem::path>& filePaths,
        const BatchRecycleCallbacks& callbacks);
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
    int doubleClickTimeMs() const;

    void setContextMenuOpen(bool open);
    void resetCursorIdle(int activeSlot, bool unhide = true);
    void updateCursorAutoHide(int activeSlot, bool allowHide);

    bool screenToClient(int slotIndex, int screenX, int screenY, int& clientX, int& clientY) const;
    MenuAction showContextMenu(int activeSlot, int screenX, int screenY, const ContextMenuState& state);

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
