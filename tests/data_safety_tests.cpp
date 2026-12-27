// Tests for the code that can lose user data (selecting, deleting, favorites, settings, PATH edits and
// similar-image cleanup), and for the thumbnail caches, GIF limits and folder scanner.
// Build and run with `./build.sh --test`.
//
// USERPROFILE and HKEY_CURRENT_USER are redirected first, so your real ~/.epsydo and registry are not touched.
// The Recycle Bin is the real one: each run leaves a few tiny "epsydo-test-*" items in it.
// Set EPSYDO_TEST_NO_BIN_DIR to a folder without a Recycle Bin (build.sh uses a WSL path) to test that case.

#include "../src/delete_plan.h"
#include "../src/favorites.h"
#include "../src/file_utils.h"
#include "../src/folder_index.h"
#include "../src/image_io.h"
#include "../src/item_selection.h"
#include "../src/settings.h"
#include "../src/similar_images.h"
#include "../src/thumb_disk_cache.h"
#include "../src/thumb_slots.h"

// Included as source to reach the PATH functions, which are private to this file.
#include "../src/install.cpp"

#include <psapi.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>

namespace fs = std::filesystem;
using platform::DeleteMode;
using platform::DeleteOutcome;

namespace {

int gFailures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            gFailures++; \
            std::printf("    FAILED line %d: %s\n", __LINE__, #cond); \
        } \
    } while (false)

fs::path gRoot;

void writeText(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string readText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

int runQuiet(const std::wstring& command) {
    return _wsystem((L"cd /d %SystemRoot% & " + command + L" >nul").c_str());
}

// Takes away read permission but still allows the file to be replaced: the case where a bad save would wipe it.
class Unreadable {
public:
    explicit Unreadable(const fs::path& p) : path_(p) {
        runQuiet(L"icacls \"" + path_.wstring() + L"\" /deny *S-1-1-0:(RD)");
    }
    ~Unreadable() { runQuiet(L"icacls \"" + path_.wstring() + L"\" /remove:d *S-1-1-0"); }
    bool works() const { return fs::exists(path_) && !std::ifstream(path_); }

private:
    fs::path path_;
};

bool makeJunction(const fs::path& link, const fs::path& target) {
    return runQuiet(L"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\"") == 0;
}

// Makes a Windows .lnk shortcut.
bool makeShortcut(const fs::path& lnk, const fs::path& target, const wchar_t* arguments = L"") {
    const platform::win32_internal::ScopedComSta com;
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> file;
    return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link->SetPath(target.c_str())) && SUCCEEDED(link->SetArguments(arguments)) &&
           SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Save(lnk.c_str(), TRUE));
}

// Deletes the files and returns what happened to each. An item that was not reported counts as Failed.
std::vector<DeleteOutcome> deleteAll(const std::vector<fs::path>& paths, const DeleteMode mode) {
    std::vector<DeleteOutcome> outcomes(paths.size(), DeleteOutcome::Failed);
    std::vector<int> reports(paths.size(), 0);
    platform::DeleteCallbacks callbacks;
    callbacks.onItemFinished = [&](const size_t i, const fs::path&, const DeleteOutcome outcome, const std::string& error) {
        outcomes[i] = outcome;
        reports[i]++;
        CHECK(error.empty() == (outcome == DeleteOutcome::Deleted));
    };
    platform::deleteFiles(nullptr, paths, mode, callbacks);
    for (const int n : reports) CHECK(n == 1);
    return outcomes;
}

using Outcomes = std::vector<DeleteOutcome>;

// ---- Favorites ----

void favoritesSurviveAnUnreadableFile() {
    const fs::path a = gRoot / "a.png";
    const fs::path b = gRoot / "b.png";
    const std::string original = file_utils::utf8FromPath(a) + "\n";
    writeText(FavoritesStore::filePath(), original);

    FavoritesStore store;
    {
        const Unreadable unreadable(FavoritesStore::filePath());
        CHECK(unreadable.works());
        store.load();
        CHECK(!store.toggle(b).has_value());
        CHECK(!store.save());
    }
    CHECK(readText(FavoritesStore::filePath()) == original);

    // Works again once the file is readable.
    CHECK(store.toggle(b) == std::optional<bool>(true));
    CHECK(store.contains(a));
    CHECK(store.contains(b));
    FavoritesStore reloaded;
    reloaded.load();
    CHECK(reloaded.entries().size() == 2);
}

void favoritesStartEmptyWhenThereIsNoFile() {
    fs::remove(FavoritesStore::filePath());
    FavoritesStore store;
    store.load();
    CHECK(store.empty());
    CHECK(store.toggle(gRoot / "a.png") == std::optional<bool>(true));
    CHECK(store.toggle(gRoot / "a.png") == std::optional<bool>(false));
    CHECK(fs::exists(FavoritesStore::filePath()));
}

void favoritesReadBomAndWindowsLineEndings() {
    writeText(FavoritesStore::filePath(), "\xEF\xBB\xBF" + file_utils::utf8FromPath(gRoot / "a.png") + "\r\n");
    FavoritesStore store;
    store.load();
    CHECK(store.contains(gRoot / "a.png"));
}

// ---- Settings ----

void settingsSurviveAnUnreadableFile() {
    fs::remove(SettingsStore::filePath());
    AppSettings big;
    big.thumbCellSize = 400;
    CHECK(SettingsStore::saveForFolder(gRoot / "one", big));
    const std::string original = readText(SettingsStore::filePath());
    {
        const Unreadable unreadable(SettingsStore::filePath());
        CHECK(unreadable.works());
        CHECK(!SettingsStore::saveForFolder(gRoot / "two", AppSettings{}));
        CHECK(!SettingsStore::saveAudioHoverVolume(77));
    }
    CHECK(readText(SettingsStore::filePath()) == original);

    CHECK(SettingsStore::saveAudioHoverVolume(77));
    CHECK(SettingsStore::loadAudioHoverVolume() == 77);
    CHECK(SettingsStore::loadForFolder(gRoot / "one").thumbCellSize == 400);
}

// ---- User PATH ----

void setTestPath(const DWORD type, const std::wstring& value) {
    platform::win32_internal::UniqueRegKey key;
    RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, key.put(), nullptr);
    RegSetValueExW(key.get(), L"Path", 0, type, reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

void installLeavesAnUnreadablePathAlone() {
    setTestPath(REG_BINARY, L"C:\\important");
    bool added = false;
    CHECK(!ensureInUserPath(L"C:\\epsydo\\bin", added));
    CHECK(!added);
    DWORD type = 0;
    CHECK(RegGetValueW(HKEY_CURRENT_USER, L"Environment", L"Path", RRF_RT_ANY, &type, nullptr, nullptr) == ERROR_SUCCESS);
    CHECK(type == REG_BINARY);
}

void installAddsToPathOnce() {
    setTestPath(REG_EXPAND_SZ, L"%USERPROFILE%\\tools;C:\\other");
    bool added = false;
    CHECK(ensureInUserPath(L"C:\\epsydo\\bin", added));
    CHECK(added);
    CHECK(ensureInUserPath(L"C:\\epsydo\\bin", added));
    CHECK(!added);
    std::wstring path;
    CHECK(regReadString(HKEY_CURRENT_USER, L"Environment", L"Path", path));
    CHECK(path == L"%USERPROFILE%\\tools;C:\\other;C:\\epsydo\\bin");
}

void installCreatesPathWhenThereIsNone() {
    regDeleteValueQuiet(HKEY_CURRENT_USER, L"Environment", L"Path");
    bool added = false;
    CHECK(ensureInUserPath(L"C:\\epsydo\\bin", added));
    CHECK(added);
}

// ---- Deleting ----

void keepLinkNamesTheLink() {
    const fs::path target = gRoot / "link-target";
    const fs::path link = gRoot / "link";
    writeText(target / "keep.txt", "keep");
    CHECK(makeJunction(link, target));
    CHECK(file_utils::isLinkPath(link));
    CHECK(!file_utils::isLinkPath(target));
    CHECK(file_utils::resolveFullPath(link).filename() == "link-target");
    CHECK(file_utils::resolveFullPathKeepLink(link).filename() == "link");
    CHECK(file_utils::resolveFullPathKeepLink(link.string() + "\\").filename() == "link");
    CHECK(file_utils::resolveFullPathKeepLink({}).empty());

    fs::remove_all(target);
    CHECK(file_utils::pathEntryExists(link));  // Broken, but still there.
    fs::remove(link);
    CHECK(!file_utils::pathEntryExists(link));
}

void deletingALinkKeepsTheRealFolder() {
    const fs::path target = gRoot / "real-folder";
    const fs::path link = gRoot / "epsydo-test-link";
    writeText(target / "keep.txt", "keep");
    for (const DeleteMode mode : {DeleteMode::RecycleBin, DeleteMode::Permanent}) {
        CHECK(makeJunction(link, target));
        CHECK(deleteAll({link}, mode) == Outcomes{DeleteOutcome::Deleted});
        CHECK(!file_utils::pathEntryExists(link));
        CHECK(readText(target / "keep.txt") == "keep");
    }
}

void recyclingFilesAndFoldersWorks() {
    const fs::path folder = gRoot / "epsydo-test-folder";
    writeText(folder / "sub" / "x.txt", "x");
    CHECK(deleteAll({folder}, DeleteMode::RecycleBin) == Outcomes{DeleteOutcome::Deleted});
    CHECK(!fs::exists(folder));

    const std::vector<fs::path> files = {gRoot / "epsydo-test-1.txt", gRoot / "epsydo-test-2.txt", gRoot / "gone.txt"};
    writeText(files[0], "1");
    writeText(files[1], "2");
    CHECK(deleteAll(files, DeleteMode::RecycleBin) == Outcomes(3, DeleteOutcome::Deleted));
    CHECK(!fs::exists(files[0]));
    CHECK(!fs::exists(files[1]));

    CHECK(deleteAll({fs::path()}, DeleteMode::RecycleBin) == Outcomes{DeleteOutcome::Failed});
}

void permanentDeleteStaysInsideTheFolder() {
    const fs::path outside = gRoot / "outside";
    const fs::path folder = gRoot / "doomed";
    writeText(outside / "keep.txt", "keep");
    writeText(folder / "sub" / "x.txt", "x");
    writeText(folder / "readonly.txt", "x");
    fs::permissions(folder / "readonly.txt", fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
            fs::perm_options::remove);
    CHECK(makeJunction(folder / "sub" / "link", outside));
    writeText(gRoot / "doomed.txt", "x");

    CHECK(deleteAll({folder, gRoot / "doomed.txt"}, DeleteMode::Permanent) == Outcomes(2, DeleteOutcome::Deleted));
    CHECK(!fs::exists(folder));
    CHECK(!fs::exists(gRoot / "doomed.txt"));
    CHECK(readText(outside / "keep.txt") == "keep");
}

void withoutARecycleBinNothingGoesUnasked() {
    const wchar_t* dir = _wgetenv(L"EPSYDO_TEST_NO_BIN_DIR");
    if (dir == nullptr || *dir == L'\0') {
        std::printf("    skipped: EPSYDO_TEST_NO_BIN_DIR is not set\n");
        return;
    }
    const std::vector<fs::path> noBin = {fs::path(dir) / "one.txt", fs::path(dir) / "two.txt"};
    for (const fs::path& f : noBin) writeText(f, "keep");
    CHECK(deleteAll({noBin[0]}, DeleteMode::RecycleBin) == Outcomes{DeleteOutcome::NoRecycleBin});
    CHECK(deleteAll(noBin, DeleteMode::RecycleBin) == Outcomes(2, DeleteOutcome::NoRecycleBin));
    for (const fs::path& f : noBin) CHECK(readText(f) == "keep");

    // Files that can be recycled still are, even when they come after one that can't.
    const fs::path a = gRoot / "epsydo-test-mixed-1.txt";
    const fs::path b = gRoot / "epsydo-test-mixed-2.txt";
    writeText(a, "a");
    writeText(b, "b");
    CHECK(deleteAll({noBin[0], a, noBin[1], b}, DeleteMode::RecycleBin) ==
          Outcomes({DeleteOutcome::NoRecycleBin, DeleteOutcome::Deleted,
                    DeleteOutcome::NoRecycleBin, DeleteOutcome::Deleted}));
    CHECK(!fs::exists(a) && !fs::exists(b));
    for (const fs::path& f : noBin) CHECK(readText(f) == "keep");

    // After the user agrees, they do go.
    CHECK(deleteAll(noBin, DeleteMode::Permanent) == Outcomes(2, DeleteOutcome::Deleted));
    for (const fs::path& f : noBin) CHECK(!fs::exists(f));
}

// ---- What a delete covers ----

void deletePlanFindsLinkSources() {
    const fs::path here = gRoot / "plan";
    const fs::path elsewhere = gRoot / "plan-sources";
    writeText(here / "plain.txt", "x");
    writeText(here / "folder" / "inside.txt", "x");
    writeText(elsewhere / "photo.png", "x");
    writeText(elsewhere / "album" / "1.png", "x");
    CHECK(makeShortcut(here / "photo.lnk", elsewhere / "photo.png"));
    CHECK(makeShortcut(here / "photo again.lnk", elsewhere / "photo.png"));
    CHECK(makeShortcut(here / "inside.lnk", here / "folder" / "inside.txt"));
    CHECK(makeShortcut(here / "broken.lnk", elsewhere / "missing.png"));
    CHECK(makeJunction(here / "album", elsewhere / "album"));

    const DeletePlan none = planDelete({here / "plain.txt", here / "folder"});
    CHECK(none.links == 0 && none.folders == 1 && none.sources.empty());
    CHECK(describeDelete(none).checkboxLabel.empty());

    const DeletePlan one = planDelete({here / "photo.lnk"});
    CHECK(one.links == 1);
    CHECK(one.sources == std::vector<fs::path>{elsewhere / "photo.png"});
    CHECK(one.linkTarget == elsewhere / "photo.png");
    CHECK(describeDelete(one).checkboxLabel == "Also delete the source file");
    CHECK(pathsToDelete(one, false) == std::vector<fs::path>{here / "photo.lnk"});
    CHECK(pathsToDelete(one, true) == std::vector<fs::path>({here / "photo.lnk", elsewhere / "photo.png"}));

    // Shared sources are listed once, and ones already being deleted or missing are left out.
    const DeletePlan many = planDelete({here / "plain.txt", here / "folder", here / "photo.lnk", here / "photo again.lnk",
            here / "inside.lnk", here / "broken.lnk", here / "album"});
    CHECK(many.links == 5 && many.folders == 1);
    CHECK(many.sources == std::vector<fs::path>({elsewhere / "album", elsewhere / "photo.png"}));
    CHECK(many.sourceFolders == 1);
    CHECK(describeDelete(many).checkboxLabel == "Also delete 1 source file and 1 folder");

    const DeletePlan broken = planDelete({here / "broken.lnk"});
    CHECK(broken.links == 1 && broken.sources.empty() && broken.linkTarget.empty());
}

void deletePlanNeverOffersUnsafeSources() {
    const fs::path here = gRoot / "unsafe";
    writeText(here / "sub" / "x.txt", "x");
    writeText(gRoot / "tool.txt", "x");
    CHECK(makeJunction(here / "sub" / "up", here));  // Points to a folder that holds the link itself.
    CHECK(makeShortcut(here / "drive.lnk", gRoot.root_path()));
    CHECK(makeShortcut(here / "home.lnk", platform::userHomeDir()));
    CHECK(makeShortcut(here / "above home.lnk", platform::userHomeDir().parent_path()));
    CHECK(makeShortcut(here / "windows.lnk", platform::systemDirs().at(0)));
    CHECK(makeShortcut(here / "notepad.lnk", platform::systemDirs().at(0) / "notepad.exe"));
    CHECK(makeShortcut(here / "command.lnk", gRoot / "tool.txt", L"--run"));
    for (const char* name : {"sub/up", "drive.lnk", "home.lnk", "above home.lnk", "windows.lnk", "notepad.lnk", "command.lnk"}) {
        const DeletePlan plan = planDelete({(here / name).make_preferred()});
        if (plan.links != 1 || !plan.sources.empty()) std::printf("    for %s:\n", name);
        CHECK(plan.links == 1);
        CHECK(plan.sources.empty());
    }
    fs::remove(here / "sub" / "up");
}

// ---- Selecting ----

void selectionFollowsWindowsRules() {
    const std::vector<fs::path> list = {"a", "b", "c", "d", "e", "f"};
    using Paths = std::vector<fs::path>;
    ItemSelection sel;
    CHECK(sel.empty());

    sel.selectOnly("b");
    sel.toggle("d");
    CHECK(sel.inOrder(list) == Paths({"b", "d"}));
    sel.toggle("b");
    CHECK(sel.inOrder(list) == Paths({"d"}));

    sel.selectOnly("b");
    sel.selectRange(list, 4, false);  // Shift+click down, then up past the start: always from "b".
    CHECK(sel.inOrder(list) == Paths({"b", "c", "d", "e"}));
    sel.selectRange(list, 0, false);
    CHECK(sel.inOrder(list) == Paths({"a", "b"}));

    sel.toggle("e");  // The next range starts at the last Ctrl+clicked item.
    sel.selectRange(list, 5, true);
    CHECK(sel.inOrder(list) == Paths({"a", "b", "e", "f"}));

    sel.toggle("a");
    sel.toggle("b");
    sel.toggle("e");
    sel.toggle("f");
    CHECK(sel.empty());  // Everything can be deselected, so Delete has nothing to act on.

    sel.selectAll(list);
    CHECK(sel.size() == 6);
    sel.selectOnly("c");
    CHECK(sel.inOrder(list) == Paths({"c"}));
}

void selectionSticksToFilesNotPositions() {
    using Paths = std::vector<fs::path>;
    ItemSelection sel;
    sel.selectOnly("b");
    sel.toggle("c");
    CHECK(sel.inOrder({"new", "c", "a", "b"}) == Paths({"c", "b"}));  // Sorted differently, with a new file on top.

    const Paths filtered = {"new", "c"};
    sel.keepOnly(filtered);  // "b" was filtered out. It must not come back selected.
    CHECK(sel.inOrder({"a", "b", "c", "new"}) == Paths({"c"}));

    sel.selectOnly("gone");
    sel.selectRange(filtered, 1, false);  // The start of the range no longer exists.
    CHECK(sel.inOrder(filtered) == Paths({"c"}));
    sel.selectRange(filtered, 9, false);
    CHECK(sel.size() == 1);
}

// ---- Similar images ----

SimilarCandidate candidate(const uint64_t bits, const int width, const int height) {
    SimilarCandidate c;
    c.hash = {bits, 0, true};
    c.width = width;
    c.height = height;
    return c;
}

void similarCleanupOnlyTakesDirectMatches() {
    // 10 bits apart is a match, 20 is not. So A~B and B~C, but A and C are different pictures.
    const std::vector<SimilarCandidate> chain = {
            candidate(0, 4000, 3000), candidate(0x3FF, 2000, 1500), candidate(0xFFFFF, 1000, 750)};
    const auto groups = groupSimilarImages(chain);
    CHECK(groups.size() == 1);
    CHECK(groups[0].members == std::vector<size_t>({0, 1, 2}));
    CHECK(groups[0].redundant.size() == 1);
    CHECK(groups[0].redundant[0].index == 1);
    CHECK(groups[0].redundant[0].keptIndex == 0);
}

void similarCleanupKeepsTheBestCopy() {
    const auto groups = groupSimilarImages(
            {candidate(0, 800, 600), candidate(1, 4000, 3000), candidate(3, 1600, 1200), candidate(~0ull, 800, 600)});
    CHECK(groups.size() == 1);
    CHECK(groups[0].members == std::vector<size_t>({1, 2, 0}));
    CHECK(groups[0].redundant.size() == 2);
    for (const auto& item : groups[0].redundant) CHECK(item.keptIndex == 1);
}

void similarIgnoresBadHashesAndDifferentShapes() {
    SimilarCandidate unreadable = candidate(0, 100, 100);
    unreadable.hash.valid = false;
    CHECK(groupSimilarImages({unreadable, unreadable}).empty());
    CHECK(groupSimilarImages({candidate(0, 1600, 900), candidate(0, 900, 1600)}).empty());
    CHECK(groupSimilarImages({}).empty());
}

void savedThumbnailsFollowTheirFile() {
    const fs::path photo = gRoot / "thumbs" / "photo.png";
    const fs::path thumb = thumb_disk_cache::pathFor(photo);
    const std::vector<uint8_t> pixels(4 * 4 * 4, 200);
    writeText(photo, "first");
    const auto time = fs::last_write_time(photo);

    CHECK(!thumb_disk_cache::isFresh(thumb, photo));
    CHECK(thumb_disk_cache::save(thumb, thumb_disk_cache::sourceTimeOf(photo), pixels.data(), 4, 4));
    CHECK(thumb_disk_cache::isFresh(thumb, photo));

    fs::last_write_time(photo, time + std::chrono::hours(1));
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));
    // An older file that takes over the path must not get the old picture either.
    fs::last_write_time(photo, time - std::chrono::hours(24));
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));

    // The file changed while its thumbnail was being made.
    const auto before = thumb_disk_cache::sourceTimeOf(photo);
    fs::last_write_time(photo, time);
    CHECK(thumb_disk_cache::save(thumb, before, pixels.data(), 4, 4));
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));

    fs::remove(photo);
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));
    CHECK(!thumb_disk_cache::save(thumb, thumb_disk_cache::sourceTimeOf(photo), pixels.data(), 4, 4));
}

void olderThumbnailsAreKept() {
    using std::chrono::hours;
    const fs::path photo = gRoot / "old-thumbs" / "photo.png";
    const fs::path thumb = thumb_disk_cache::pathFor(photo);
    writeText(photo, "photo");
    const auto now = fs::last_write_time(photo);
    const auto thumbText = [&]() {
        std::ifstream in(thumb, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };

    // Older versions saved a thumbnail without a stamp, so it is newer than its photo.
    fs::last_write_time(photo, now - hours(48));
    writeText(thumb, "made by an older version");
    CHECK(thumb_disk_cache::isFresh(thumb, photo));
    CHECK(thumb_disk_cache::isFresh(thumb, photo));
    CHECK(thumbText() == "made by an older version");

    // From then on it follows the photo like any other.
    fs::last_write_time(photo, now - hours(72));
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));
    fs::last_write_time(photo, now + hours(1));
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));

    // The photo changed after an older version made its thumbnail.
    fs::remove(thumb);
    writeText(thumb, "made by an older version");
    CHECK(!thumb_disk_cache::isFresh(thumb, photo));

    // Folders have thumbnails too.
    const fs::path folder = gRoot / "old-thumbs" / "folder";
    fs::create_directories(folder);
    fs::last_write_time(folder, now - hours(48));
    const fs::path folderThumb = thumb_disk_cache::pathFor(folder);
    writeText(folderThumb, "made by an older version");
    CHECK(thumb_disk_cache::isFresh(folderThumb, folder));
    CHECK(thumb_disk_cache::isFresh(folderThumb, folder));
}

ThumbGpuSlot slotInfo(const std::string& key) {
    ThumbGpuSlot info;
    info.key = key;
    return info;
}

void loadedThumbnailsStayWithTheirFile() {
    ThumbSlots slots;
    slots.reset(4);
    slots.setFiles({"a|1", "b|1", "c|1"}, 1);
    const auto a = slots.place(0, slotInfo("a|1"), 2);
    const auto b = slots.place(1, slotInfo("b|1"), 2);
    CHECK(a.has_value() && b.has_value() && a != b);

    // The list changes order: the pictures move along with their files.
    slots.setFiles({"c|1", "b|1", "a|1"}, 3);
    CHECK(slots.find(2) == a && slots.find(1) == b && !slots.find(0).has_value());

    // Another file took over a's path. Its old picture must not be used.
    slots.setFiles({"c|1", "b|1", "a|2"}, 4);
    CHECK(!slots.find(2).has_value() && slots.find(1) == b);

    // Going to another folder and back finds the pictures again.
    slots.setFiles({"x|1"}, 5);
    CHECK(!slots.find(0).has_value());
    slots.setFiles({"b|1"}, 6);
    CHECK(slots.find(0) == b);

    slots.forgetCurrentFolder();
    CHECK(!slots.find(0).has_value());
}

void preloadingNeverPushesOutWhatIsOnScreen() {
    ThumbSlots slots;
    slots.reset(3);
    slots.setFiles({"old"}, 1);
    CHECK(slots.place(0, slotInfo("old"), 1).has_value());
    slots.setFiles({"a", "b", "c", "d", "e"}, 2);
    const uint64_t preload = 3, onScreen = 4;
    CHECK(slots.place(0, slotInfo("a"), onScreen).has_value());
    CHECK(slots.place(1, slotInfo("b"), onScreen).has_value());
    CHECK(slots.place(2, slotInfo("c"), preload).has_value());  // Replaces the other folder's picture.
    CHECK(!slots.place(3, slotInfo("d"), preload).has_value());
    CHECK(slots.find(0).has_value() && slots.find(1).has_value() && slots.find(2).has_value());

    CHECK(slots.place(3, slotInfo("d"), onScreen).has_value());  // Needed on screen: the preloaded one makes room.
    CHECK(!slots.find(2).has_value());
    CHECK(!slots.place(4, slotInfo("e"), onScreen).has_value());
    CHECK(slots.find(0).has_value() && slots.find(1).has_value() && slots.find(3).has_value());
}

void thumbnailTextureStaysWithinLimits() {
    const ThumbAtlasSize normal = ThumbAtlasSize::choose(216, 117);
    CHECK(normal.firstMip == 0 && normal.slots() == 240);
    const ThumbAtlasSize smallTiles = ThumbAtlasSize::choose(96, 960);
    CHECK(smallTiles.firstMip > 0 && smallTiles.slots() >= 960 * 5 / 4);

    for (int cell = 64; cell <= 512; cell++) {
        for (const auto& [width, height] : {std::pair{1920, 1080}, std::pair{3840, 2160}, std::pair{7680, 4320}}) {
            const size_t onScreen = static_cast<size_t>(width / cell) * (height / cell + 2);
            const ThumbAtlasSize size = ThumbAtlasSize::choose(cell, onScreen);
            CHECK(size.layers > 0 && size.layers <= 255);  // Filament can't handle more.
            CHECK(size.slots() >= onScreen + ThumbAtlasSize::FIXED_SLOTS);
            CHECK(size.bytes() <= ThumbAtlasSize::MAX_BYTES * 3 / 2);
        }
    }
}

// A GIF where each frame draws one pixel.
void writeGif(const fs::path& path, const int width, const int height, const int frames) {
    std::string gif = "GIF89a";
    const auto u16 = [&gif](const int v) {
        gif += static_cast<char>(v & 0xFF);
        gif += static_cast<char>(v >> 8);
    };
    u16(width);
    u16(height);
    gif += std::string("\x80\x00\x00", 3);                      // Two colors:
    gif += std::string("\x00\x00\x00\xFF\xFF\xFF", 6);          // black and white.
    for (int i = 0; i < frames; i++) {
        gif += std::string("\x21\xF9\x04\x00\x05\x00\x00\x00", 8);  // 50 ms.
        gif += std::string("\x2C\x00\x00\x00\x00\x01\x00\x01\x00\x00", 10);
        gif += std::string("\x02\x02\x44\x01\x00", 5);
    }
    gif += '\x3B';
    writeText(path, gif);
}

uint64_t peakMemory() {
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
    return counters.PeakPagefileUsage;
}

void hugeGifsShowOnlyTheirFirstFrame() {
    const fs::path gif = gRoot / "gif" / "test.gif";
    writeGif(gif, 20, 10, 5);
    const LoadedImage normal = decodeImageFile(gif, /*decodeAnimation=*/true);
    CHECK(normal.pixels != nullptr && normal.width == 20 && normal.height == 10);
    CHECK(normal.animation.has_value() && normal.animation->frames.size() == 5);

    writeGif(gif, 20, 10, 601);
    const LoadedImage many = decodeImageFile(gif, true);
    CHECK(many.pixels != nullptr && !many.animation.has_value());

    writeGif(gif, 3000, 3000, 40);  // 1.4 GB when every frame is decoded.
    const uint64_t before = peakMemory();
    const LoadedImage big = decodeImageFile(gif, true);
    CHECK(big.pixels != nullptr && big.width == 3000 && !big.animation.has_value());
    CHECK(peakMemory() - before < 300ull * 1024 * 1024);

    // Cut off in the middle, and not a GIF at all after the header.
    writeText(gif, readText(gif).substr(0, 40));
    decodeImageFile(gif, true);
    writeText(gif, "GIF89a" + std::string(200, '\x21'));
    decodeImageFile(gif, true);
}

void folderScannerSwitchesFolders() {
    const fs::path one = gRoot / "scan" / "one", two = gRoot / "scan" / "two";
    writeText(one / "a.png", "a");
    writeText(one / "note.txt", "n");
    writeText(two / "b.png", "b");
    FolderIndex index;
    for (int i = 0; i < 50; i++) {  // The last folder wins, however the scans overlap.
        index.setDirectory(one);
        index.setDirectory(two);
    }
    CHECK(index.waitUntilReady(std::chrono::seconds(10)));
    CHECK(index.allFiles().size() == 1 && index.allFiles()[0].filename() == "b.png");

    index.setDirectory(one);
    const FolderIndex::WriteTimes times = index.writeTimes();
    CHECK(times.size() == 2);
    const auto it = times.find(index.allFiles().at(0).native());
    CHECK(it != times.end() && it->second == fs::last_write_time(one / "a.png"));
    index.stop();
}

}  // namespace

int main() {
    std::error_code ec;
    gRoot = fs::canonical(fs::temp_directory_path()) / ("epsydo-tests-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(gRoot / "home");
    _wputenv_s(L"USERPROFILE", (gRoot / "home").c_str());

    const std::wstring regPath = L"Software\\epsydo-tests-" + std::to_wstring(GetCurrentProcessId());
    platform::win32_internal::UniqueRegKey fakeHkcu;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, regPath.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr,
                fakeHkcu.put(), nullptr) != ERROR_SUCCESS ||
        platform::epsydoHomeDir() != gRoot / "home" / ".epsydo") {
        std::printf("Could not set up a safe test area; stopping before touching anything.\n");
        return 2;
    }

    struct Test {
        const char* name;
        void (*run)();
        bool fakeRegistry = false;
    };
    const Test tests[] = {
            {"favorites survive an unreadable file", favoritesSurviveAnUnreadableFile},
            {"favorites start empty when there is no file", favoritesStartEmptyWhenThereIsNoFile},
            {"favorites read BOM and Windows line endings", favoritesReadBomAndWindowsLineEndings},
            {"settings survive an unreadable file", settingsSurviveAnUnreadableFile},
            {"install leaves an unreadable PATH alone", installLeavesAnUnreadablePathAlone, true},
            {"install adds to PATH once", installAddsToPathOnce, true},
            {"install creates PATH when there is none", installCreatesPathWhenThereIsNone, true},
            {"keep-link paths name the link", keepLinkNamesTheLink},
            {"deleting a link keeps the real folder", deletingALinkKeepsTheRealFolder},
            {"recycling files and folders works", recyclingFilesAndFoldersWorks},
            {"permanent delete stays inside the folder", permanentDeleteStaysInsideTheFolder},
            {"without a Recycle Bin nothing goes unasked", withoutARecycleBinNothingGoesUnasked},
            {"delete plan finds link sources", deletePlanFindsLinkSources},
            {"delete plan never offers unsafe sources", deletePlanNeverOffersUnsafeSources},
            {"selection follows Windows rules", selectionFollowsWindowsRules},
            {"selection sticks to files, not positions", selectionSticksToFilesNotPositions},
            {"similar cleanup only takes direct matches", similarCleanupOnlyTakesDirectMatches},
            {"similar cleanup keeps the best copy", similarCleanupKeepsTheBestCopy},
            {"similar ignores bad hashes and different shapes", similarIgnoresBadHashesAndDifferentShapes},
            {"saved thumbnails follow their file", savedThumbnailsFollowTheirFile},
            {"thumbnails from older versions are kept", olderThumbnailsAreKept},
            {"loaded thumbnails stay with their file", loadedThumbnailsStayWithTheirFile},
            {"preloading never pushes out what is on screen", preloadingNeverPushesOutWhatIsOnScreen},
            {"thumbnail texture stays within limits", thumbnailTextureStaysWithinLimits},
            {"huge GIFs show only their first frame", hugeGifsShowOnlyTheirFirstFrame},
            {"folder scanner switches folders", folderScannerSwitchesFolders},
    };
    for (const Test& test : tests) {
        std::printf("%s\n", test.name);
        std::fflush(stdout);
        // Never run a registry test against the real HKEY_CURRENT_USER.
        if (test.fakeRegistry && RegOverridePredefKey(HKEY_CURRENT_USER, fakeHkcu.get()) != ERROR_SUCCESS) {
            CHECK(!"could not redirect the registry");
            continue;
        }
        const int before = gFailures;
        try {
            test.run();
        } catch (const std::exception& e) {
            gFailures++;
            std::printf("    FAILED: %s\n", e.what());
        }
        if (test.fakeRegistry) RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (gFailures == before) std::printf("    ok\n");
    }

    fakeHkcu.reset();
    RegDeleteTreeW(HKEY_CURRENT_USER, regPath.c_str());
    fs::remove_all(gRoot, ec);
    std::printf(gFailures == 0 ? "All tests passed.\n" : "%d check(s) failed.\n", gFailures);
    return gFailures == 0 ? 0 : 1;
}
