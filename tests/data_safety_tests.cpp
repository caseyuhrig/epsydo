// Tests for the code that can lose user data: selecting, deleting, favorites, settings, PATH edits and
// similar-image cleanup.
// Build and run with `./build.sh --test`.
//
// USERPROFILE and HKEY_CURRENT_USER are redirected first, so your real ~/.epsydo and registry are not touched.
// The Recycle Bin is the real one: each run leaves a few tiny "epsydo-test-*" items in it.
// Set EPSYDO_TEST_NO_BIN_DIR to a folder without a Recycle Bin (build.sh uses a WSL path) to test that case.

#include "../src/core/compressed_file.hpp"
#include "../src/core/delete_plan.hpp"
#include "../src/explorer/explorer_context_menu.hpp"
#include "../src/core/favorites.hpp"
#include "../src/core/file_utils.hpp"
#include "../src/core/folder_index.hpp"
#include "../src/media/image_io.hpp"
#include "../src/core/item_selection.hpp"
#include "../src/media/media_art.hpp"
#include "../src/media/media_decode.hpp"
#include "../src/core/settings.hpp"
#include "../src/media/similar_images.hpp"
#include "../src/ui/container_layouts.hpp"
#include "../src/ui/ui_control.hpp"
#include "../src/ui/ui_icons.hpp"
#include "../src/ui/ui_input_router.hpp"

// Included as source to reach the PATH functions, which are private to this file.
#include "../src/platform/win32_install.cpp"

// Lightweight stubs so epsydo_tests can link src/media_art.cpp without FFmpeg or ThumbGenerator.
namespace {
float gStubVideoDisplayAspect = 16.0f / 9.0f;
platform::RgbaBitmap gStubExtractedScene;
}

namespace media {
platform::RgbaBitmap extractVideoCoverArtRgba(
        const std::filesystem::path&, int, EmbeddedArtPreference, int, const std::function<bool()>&) {
    return {};
}
float probeVideoDisplayAspect(
        const std::filesystem::path&, int, const std::function<bool()>&) {
    return gStubVideoDisplayAspect;
}
platform::RgbaBitmap extractBestVideoSceneRgba(
        const std::filesystem::path&, int, int, const std::function<bool()>&) {
    return gStubExtractedScene;
}
}  // namespace media

std::vector<ThumbMipLevel> ThumbGenerator::buildMipChain(
        const uint8_t* rgba, const int width, const int height, bool) {
    if (rgba == nullptr || width <= 0 || height <= 0) return {};
    ThumbMipLevel base;
    base.width = width;
    base.height = height;
    base.rgba.assign(rgba, rgba + static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    return {std::move(base)};
}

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

void unifiedSortingAndDirections() {
    using std::chrono::hours;
    const fs::path dir = gRoot / "sort-test";
    const fs::path imgOld = dir / "a_old.png";
    const fs::path wavMid = dir / "b_mid.wav";
    const fs::path imgMid2 = dir / "c_newer.jpg";
    const fs::path mp4New = dir / "d_newest.mp4";
    writeText(imgOld, "img1");
    writeText(wavMid, "wav");
    writeText(imgMid2, "img2");
    writeText(mp4New, "mp4");
    const auto now = fs::last_write_time(mp4New);
    fs::last_write_time(imgOld, now - hours(40));
    fs::last_write_time(wavMid, now - hours(30));
    fs::last_write_time(imgMid2, now - hours(20));
    fs::last_write_time(mp4New, now - hours(10));

    auto names = [](const std::vector<fs::path>& list) {
        std::vector<std::string> out;
        for (const auto& p : list) out.push_back(file_utils::utf8FromPath(p.filename()));
        return out;
    };

    FolderIndex idx;
    idx.setDirectory(dir);
    // Default: LastModified Descending (newest first, images and non-images sorted together).
    CHECK(idx.sortOrder() == FolderSortOrder::LastModified && !idx.sortAscending());
    CHECK(names(idx.allNonDirectoryFiles()) == std::vector<std::string>({"d_newest.mp4", "c_newer.jpg", "b_mid.wav", "a_old.png"}));

    // Explicit LastModified Ascending (oldest first).
    idx.setSortOrder(FolderSortOrder::LastModified, std::nullopt, true);
    CHECK(idx.sortAscending());
    CHECK(names(idx.allNonDirectoryFiles()) == std::vector<std::string>({"a_old.png", "b_mid.wav", "c_newer.jpg", "d_newest.mp4"}));

    // Switching field to Name without explicit direction uses Name's natural default (Ascending).
    idx.setSortOrder(FolderSortOrder::Name);
    CHECK(idx.sortOrder() == FolderSortOrder::Name && idx.sortAscending());
    CHECK(names(idx.allNonDirectoryFiles()) == std::vector<std::string>({"a_old.png", "b_mid.wav", "c_newer.jpg", "d_newest.mp4"}));

    // Explicit Name Descending (Z -> A).
    idx.setSortOrder(FolderSortOrder::Name, std::nullopt, false);
    CHECK(!idx.sortAscending());
    CHECK(names(idx.allNonDirectoryFiles()) == std::vector<std::string>({"d_newest.mp4", "c_newer.jpg", "b_mid.wav", "a_old.png"}));

    // Switching back to LastModified without explicit direction uses Descending (newest first).
    idx.setSortOrder(FolderSortOrder::LastModified);
    CHECK(idx.sortOrder() == FolderSortOrder::LastModified && !idx.sortAscending());
    idx.stop();
}

void settingsSortDirectionPersistence() {
    const fs::path folderA = gRoot / "settings-sort" / "a";
    const fs::path folderB = gRoot / "settings-sort" / "b";
    fs::create_directories(folderA);
    fs::create_directories(folderB);

    AppSettings s;
    s.sortOrder = 0;
    s.sortAscending = true;  // Last modified, oldest first
    CHECK(SettingsStore::saveForFolder(folderA, s));
    const AppSettings loadedA = SettingsStore::loadForFolder(folderA);
    CHECK(loadedA.sortOrder == 0 && loadedA.sortAscending);

    s.sortOrder = 1;
    s.sortAscending = false;  // Name, Z -> A
    CHECK(SettingsStore::saveForFolder(folderB, s));
    const AppSettings loadedB = SettingsStore::loadForFolder(folderB);
    CHECK(loadedB.sortOrder == 1 && !loadedB.sortAscending);

    // Legacy settings.ini entry with sort_order=name and no sort_direction defaults to Ascending.
    const fs::path folderLegacy = gRoot / "settings-sort" / "legacy";
    fs::create_directories(folderLegacy);
    writeText(SettingsStore::filePath(),
            "[folder \"" + file_utils::utf8FromPath(folderLegacy) + "\"]\nsort_order=name\n");
    const AppSettings loadedLegacy = SettingsStore::loadForFolder(folderLegacy);
    CHECK(loadedLegacy.sortOrder == 1 && loadedLegacy.sortAscending);
}

void mediaTitleParsingAndCompositing() {
    // 1. Movie with year & release tags.
    {
        const auto q = media_art::parseMediaTitle(gRoot / "The.Matrix.1999.1080p.BluRay.x264-GRP.mkv", false);
        CHECK(q.valid());
        CHECK(q.kind == media_art::MediaQueryKind::Movie);
        CHECK(q.title == "The Matrix");
        CHECK(q.year.has_value() && *q.year == 1999);
    }
    // 2. Movie whose title contains a year-like number ("Blade Runner 2049 (2017)").
    {
        const auto q = media_art::parseMediaTitle(gRoot / "Blade Runner 2049 (2017) [2160p].mp4", false);
        CHECK(q.valid());
        CHECK(q.kind == media_art::MediaQueryKind::Movie);
        CHECK(q.title == "Blade Runner 2049");
        CHECK(q.year.has_value() && *q.year == 2017);
    }
    // 3. TV Episode with SxxExx tag.
    {
        const auto q = media_art::parseMediaTitle(gRoot / "Breaking.Bad.S01E02.720p.BluRay.mkv", false);
        CHECK(q.valid());
        CHECK(q.kind == media_art::MediaQueryKind::TvEpisode);
        CHECK(q.title == "Breaking Bad");
        CHECK(q.season.has_value() && *q.season == 1);
        CHECK(q.episode.has_value() && *q.episode == 2);

        // Dash-separated titles (e.g. Windows colon replacement "Show - Subtitle - S02E01 - Ep.mkv")
        // normalize to the exact same cacheKey as dot-separated titles, while preserving internal hyphens.
        const auto dashEp = media_art::parseMediaTitle(
                gRoot / "Cyberpunk - Edgerunners - S02E01 - Last Chance for a Slow Dance.mkv", false);
        const auto dotEp = media_art::parseMediaTitle(
                gRoot / "Cyberpunk.Edgerunners.S02E01.1080p.WEB-DL.mkv", false);
        CHECK(dashEp.valid() && dotEp.valid());
        CHECK(dashEp.title == "Cyberpunk Edgerunners");
        CHECK(dashEp.cacheKey == dotEp.cacheKey);
        CHECK(dashEp.season.has_value() && *dashEp.season == 2);
        CHECK(dashEp.episode.has_value() && *dashEp.episode == 1);

        const auto hyphenEp = media_art::parseMediaTitle(gRoot / "Spider-Man - S01E03 - Title.mkv", false);
        CHECK(hyphenEp.valid() && hyphenEp.title == "Spider-Man");
    }
    // 4. TV Episode inside Show/Season 2/05 - Title.mkv.
    {
        const auto q = media_art::parseMediaTitle(gRoot / "The Office" / "Season 2" / "05 - Halloween.mkv", false);
        CHECK(q.valid());
        CHECK(q.kind == media_art::MediaQueryKind::TvEpisode);
        CHECK(q.title == "The Office");
        CHECK(q.season.has_value() && *q.season == 2);
        CHECK(q.episode.has_value() && *q.episode == 5);
    }
    // 5. Camera clips, date-stamped recordings, and ignored system folders are skipped.
    {
        CHECK(!media_art::parseMediaTitle(gRoot / "IMG_4821.MOV", false).valid());
        CHECK(!media_art::parseMediaTitle(gRoot / "2025-04-12_14-30-00.mp4", false).valid());
        CHECK(!media_art::parseMediaTitle(gRoot / "Screen Recording 2025.mp4", false).valid());
        CHECK(!media_art::parseMediaTitle(gRoot / "Downloads", true).valid());

        // Personal folders (e.g. "Mama" with family videos, or "Vacation 2025" with photos + a video)
        // must keep the normal folder look and never be misidentified as movies.
        const fs::path mamaDir = gRoot / "personal-folders" / "Mama";
        fs::create_directories(mamaDir);
        writeText(mamaDir / "clip1.mp4", "dummy");
        CHECK(!media_art::parseMediaTitle(mamaDir, true).valid());

        const fs::path vacDir = gRoot / "personal-folders" / "Vacation 2025";
        fs::create_directories(vacDir);
        writeText(vacDir / "clip1.mp4", "dummy");
        writeText(vacDir / "p1.jpg", "dummy");
        writeText(vacDir / "p2.jpg", "dummy");
        writeText(vacDir / "p3.jpg", "dummy");
        CHECK(!media_art::parseMediaTitle(vacDir, true).valid());

        // Folders must NEVER be treated as movies/shows — only video files with a video extension.
        const fs::path releaseDir = gRoot / "personal-folders" / "Mama (2013) [1080p]";
        fs::create_directories(releaseDir);
        writeText(releaseDir / "Mama.2013.mkv", "dummy");
        CHECK(!media_art::parseMediaTitle(releaseDir, true).valid());
        const auto relQ = media_art::parseMediaTitle(releaseDir / "Mama.2013.mkv", false);
        CHECK(relQ.valid() && relQ.kind == media_art::MediaQueryKind::Movie);
    }
    // 6. Compositors produce crisp opaque 512x288 RGBA 16:9 cards.
    {
        std::vector<uint8_t> backdrop(320u * 180u * 4u, 255);
        for (size_t i = 0; i < 320u * 180u; i++) {
            backdrop[i * 4 + 0] = 40;
            backdrop[i * 4 + 1] = 90;
            backdrop[i * 4 + 2] = 160;
        }
        std::vector<uint8_t> logo(160u * 60u * 4u, 0);
        for (size_t i = 0; i < 160u * 60u; i++) {
            logo[i * 4 + 0] = 250;
            logo[i * 4 + 1] = 240;
            logo[i * 4 + 2] = 220;
            logo[i * 4 + 3] = 255;
        }
        const auto withLogo = media_art::composeLandscapeCardWithLogo(
                backdrop.data(), 320, 180, logo.data(), 160, 60, 512, 288);
        CHECK(withLogo.size() == 512u * 288u * 4u);
        CHECK(withLogo[3] == 255);

        std::vector<uint8_t> poster(200u * 300u * 4u, 255);
        for (size_t i = 0; i < 200u * 300u; i++) {
            poster[i * 4 + 0] = 200;
            poster[i * 4 + 1] = 60;
            poster[i * 4 + 2] = 40;
        }
        const auto fromPoster = media_art::composeLandscapeCardFromPoster(
                backdrop.data(), 320, 180, poster.data(), 200, 300, 512, 288);
        CHECK(fromPoster.size() == 512u * 288u * 4u);
        // Center pixel should show the crisp red foreground poster.
        const size_t mid = (144u * 512u + 256u) * 4u;
        CHECK(fromPoster[mid + 0] > 170 && fromPoster[mid + 2] < 80);

        // Top-left corner mini-poster overlay (2/3 height): top-left shows red poster, right side stays blue scene.
        const auto cornerOverlay = media_art::composeSceneWithCornerPoster(
                backdrop.data(), 320, 180, poster.data(), 200, 300, 512, 288);
        CHECK(cornerOverlay.size() == 512u * 288u * 4u);
        const size_t topLeftPosterPx = (80u * 512u + 60u) * 4u;
        const size_t rightScenePx = (144u * 512u + 420u) * 4u;
        CHECK(cornerOverlay[topLeftPosterPx + 0] > 170 && cornerOverlay[topLeftPosterPx + 2] < 80);
        CHECK(cornerOverlay[rightScenePx + 2] > 140 && cornerOverlay[rightScenePx + 0] < 70);
    }
    // 7. Local sidecar artwork preserves exact video aspect in Landscape mode and poster aspect in Poster mode,
    //    and never hijacks bare sibling "<stem>.png" files or widens portrait/square videos.
    {
        const fs::path movieDir = gRoot / "media-art-local" / "Inception (2010)";
        fs::create_directories(movieDir);
        const fs::path videoFile = movieDir / "Inception.2010.mkv";
        writeText(videoFile, "dummy");
        std::vector<uint8_t> posterRgba(200u * 300u * 4u, 255);
        CHECK(writePngFileAtomic(movieDir / "poster.png", posterRgba.data(), 200, 300));

        gStubVideoDisplayAspect = 16.0f / 9.0f;
        const auto land169 = media_art::tryLoadLocalOrCachedMediaArt(
                videoFile, false, MediaArtMode::LandscapeCard, 512, false);
        CHECK(land169.width == 512 && land169.height == 288);

        // A 4:3 video keeps its exact 4:3 aspect ratio (512x384), never forced to 16:9.
        gStubVideoDisplayAspect = 4.0f / 3.0f;
        const auto land43 = media_art::tryLoadLocalOrCachedMediaArt(
                videoFile, false, MediaArtMode::LandscapeCard, 512, false);
        CHECK(land43.width == 512 && land43.height == 384);

        // MoviePoster override uses the poster's natural 2:3 aspect ratio.
        const auto post = media_art::tryLoadLocalOrCachedMediaArt(
                videoFile, false, MediaArtMode::MoviePoster, 512, false);
        CHECK(post.width == 200 && post.height == 300);

        // A sibling "<stem>.png" next to a non-movie generated "<stem>.mp4" must NOT be hijacked as poster art.
        const fs::path genDir = gRoot / "media-art-local" / "generated";
        fs::create_directories(genDir);
        const fs::path genVideo = genDir / "my_render.mp4";
        writeText(genVideo, "dummy");
        CHECK(writePngFileAtomic(genDir / "my_render.png", posterRgba.data(), 200, 300));
        gStubVideoDisplayAspect = 9.0f / 16.0f;
        const auto genLand = media_art::tryLoadLocalOrCachedMediaArt(
                genVideo, false, MediaArtMode::LandscapeCard, 512, false);
        CHECK(genLand.rgba.empty());
        gStubVideoDisplayAspect = 16.0f / 9.0f;
    }
    // 8. SettingsStore persists use_movie_posters per folder and tmdb_api_key globally.
    {
        const fs::path folderM = gRoot / "settings-media" / "movies";
        fs::create_directories(folderM);
        AppSettings s;
        s.useMoviePosters = true;
        CHECK(SettingsStore::saveForFolder(folderM, s));
        CHECK(SettingsStore::loadForFolder(folderM).useMoviePosters);

        CHECK(SettingsStore::saveTmdbApiKey("test_tmdb_key_12345"));
        CHECK(SettingsStore::loadTmdbApiKey() == "test_tmdb_key_12345");
        CHECK(SettingsStore::saveTmdbApiKey(""));
        CHECK(SettingsStore::loadTmdbApiKey().empty());
    }
}

void reviewRegressionChecks() {
    // 1. FolderIndex::refresh must never insert a focused directory or non-image into the image list.
    {
        const fs::path dir = gRoot / "refresh-focus-check";
        const fs::path subDir = dir / "subfolder";
        const fs::path imgFile = dir / "photo.png";
        const fs::path vidFile = dir / "clip.mp4";
        fs::create_directories(subDir);
        writeText(imgFile, "png");
        writeText(vidFile, "mp4");

        FolderIndex idx;
        idx.setDirectory(dir);
        CHECK(idx.allFiles().size() == 1);
        CHECK(idx.allDirectories().size() == 1);
        CHECK(idx.allOtherFiles().size() == 1);

        // Refresh focusing on a folder or video must keep categories mutually exclusive.
        idx.refresh(subDir);
        CHECK(idx.allFiles().size() == 1);
        CHECK(idx.allDirectories().size() == 1);
        CHECK(idx.allNonDirectoryFiles().size() == 2);

        idx.refresh(vidFile);
        CHECK(idx.allFiles().size() == 1);
        CHECK(idx.allOtherFiles().size() == 1);
        CHECK(idx.allNonDirectoryFiles().size() == 2);
        idx.stop();
    }

    // 2. Mixed link + regular file delete confirmation must not claim "Only the links will be deleted".
    {
        DeletePlan mixed;
        mixed.items = {gRoot / "photo.jpg", gRoot / "shortcut.lnk"};
        mixed.links = 1;
        mixed.sources = {gRoot / "target.jpg"};
        const DeletePrompt prompt = describeDelete(mixed);
        CHECK(prompt.message.find("Only the links will be deleted") == std::string::npos);
        CHECK(prompt.message.find("All 2 selected items will be deleted") != std::string::npos);

        DeletePlan allLinks;
        allLinks.items = {gRoot / "a.lnk", gRoot / "b.lnk"};
        allLinks.links = 2;
        allLinks.sources = {gRoot / "t1.jpg", gRoot / "t2.jpg"};
        const DeletePrompt linksPrompt = describeDelete(allLinks);
        CHECK(linksPrompt.message.find("Only the links will be deleted") != std::string::npos);
    }

    // 3. FileStamp detects in-place file overwrites.
    {
        const fs::path p = gRoot / "stamp-test.png";
        writeText(p, "version1");
        const file_utils::FileStamp s1 = file_utils::readFileStamp(p);
        CHECK(s1.valid);
        writeText(p, "version2-longer-content");
        const file_utils::FileStamp s2 = file_utils::readFileStamp(p);
        CHECK(s2.valid);
        CHECK(s1 != s2);
    }
}

void tvOverlayTitleCasingAndResolution() {
    // 1. Smart Title Case fallback formatting & service disambiguation cleanup.
    CHECK(media_art::formatDisplayTitle("blade runner 2099") == "Blade Runner 2099");
    CHECK(media_art::formatDisplayTitle("the lord of the rings") == "The Lord of the Rings");
    CHECK(media_art::formatDisplayTitle("csi miami") == "CSI Miami");
    CHECK(media_art::formatDisplayTitle("VisionQuest") == "VisionQuest");
    CHECK(media_art::formatDisplayTitle("spider-man and the x-files") == "Spider-Man and the X-Files");
    CHECK(media_art::formatDisplayTitle("marvel's agents of shield") == "Marvel's Agents of Shield");
    CHECK(media_art::formatDisplayTitle("BLADE RUNNER 2099") == "Blade Runner 2099");
    CHECK(media_art::cleanServiceTitleForDisplay("The Odyssey (2026 film)") == "The Odyssey");
    CHECK(media_art::cleanServiceTitleForDisplay("Musk (film)") == "Musk");
    CHECK(media_art::cleanServiceTitleForDisplay("The Matrix (1999)") == "The Matrix");
    CHECK(media_art::cleanServiceTitleForDisplay("The Office (US)") == "The Office (US)");

    // 2. Non-video items, folders, and yearless personal clips return std::nullopt;
    //    TV episodes and movies with release year return overlay info.
    CHECK(!media_art::resolveMediaOverlayInfo(gRoot / "photo.jpg", false).has_value());
    CHECK(!media_art::resolveMediaOverlayInfo(gRoot / "my_render.mp4", false, /*checkDiskCache=*/false).has_value());
    CHECK(!media_art::resolveMediaOverlayInfo(gRoot / "Blade Runner 2099" / "Season 1", true).has_value());
    CHECK(!media_art::resolveMediaOverlayInfo(gRoot / "Inception (2010)", true).has_value());

    const auto mov = media_art::resolveMediaOverlayInfo(
            gRoot / "Inception.2010.1080p.mkv", false, /*checkDiskCache=*/false);
    CHECK(mov.has_value());
    CHECK(mov->kind == media_art::MediaQueryKind::Movie);
    CHECK(mov->title == "Inception");
    CHECK(mov->year.has_value() && *mov->year == 2010);

    const auto ep = media_art::resolveMediaOverlayInfo(
            gRoot / "blade.runner.2099.s01e02.1080p.mkv", false, /*checkDiskCache=*/false);
    CHECK(ep.has_value());
    CHECK(ep->kind == media_art::MediaQueryKind::TvEpisode);
    CHECK(ep->title == "Blade Runner 2099");
    CHECK(ep->season.has_value() && *ep->season == 1);
    CHECK(ep->episode.has_value() && *ep->episode == 2);

    auto fnvHashHex = [](const std::string& s) -> std::string {
        uint64_t hash = 14695981039346656037ULL;
        for (const unsigned char ch : s) {
            hash ^= ch;
            hash *= 1099511628211ULL;
        }
        char hashBuf[24];
        std::snprintf(hashBuf, sizeof(hashBuf), "%016llx", static_cast<unsigned long long>(hash));
        return std::string(hashBuf);
    };

    // 3. Cached service-cased TV title in ~/.epsydo/media/index/<hash>.json overrides fallback casing.
    const auto vqParsed = media_art::resolveMediaOverlayInfo(
            gRoot / "visionquest.s01e03.1080p.mkv", false, /*checkDiskCache=*/false);
    CHECK(vqParsed.has_value());
    CHECK(vqParsed->title == "Visionquest");
    const fs::path idxFile = media_art::mediaCacheRootDir() / "index" / (fnvHashHex(vqParsed->cacheKey) + ".json");
    writeText(idxFile,
            "{\n"
            "  \"status\": \"ok\",\n"
            "  \"checked_at\": 1700000000,\n"
            "  \"provider\": \"tvmaze\",\n"
            "  \"media_type\": \"tv\",\n"
            "  \"media_id\": \"12345\",\n"
            "  \"title\": \"VisionQuest\"\n"
            "}\n");

    const auto vqCached = media_art::resolveMediaOverlayInfo(
            gRoot / "visionquest.s01e03.1080p.mkv", false, /*checkDiskCache=*/true);
    CHECK(vqCached.has_value());
    CHECK(vqCached->title == "VisionQuest");
    CHECK(vqCached->season.has_value() && *vqCached->season == 1);
    CHECK(vqCached->episode.has_value() && *vqCached->episode == 3);

    // 4. Cached Wikipedia movie title strips "(2026 film)" and poster-only movie extracts video_scene.png.
    const fs::path odysseyVideo = gRoot / "The.Odyssey.2026.2160p.HDR.AV1.Opus.Multi5.mkv";
    writeText(odysseyVideo, "dummy");
    const media_art::ParsedMediaQuery odysseyQ = media_art::parseMediaTitle(odysseyVideo, false);
    CHECK(odysseyQ.valid() && odysseyQ.kind == media_art::MediaQueryKind::Movie);
    const std::string odysseyHash = fnvHashHex(odysseyQ.cacheKey);
    writeText(media_art::mediaCacheRootDir() / "index" / (odysseyHash + ".json"),
            "{\n"
            "  \"status\": \"ok\",\n"
            "  \"checked_at\": 1700000000,\n"
            "  \"provider\": \"wiki\",\n"
            "  \"media_type\": \"movie\",\n"
            "  \"media_id\": \"" + odysseyHash + "\",\n"
            "  \"title\": \"The Odyssey (2026 film)\"\n"
            "}\n");
    const auto odysseyOv = media_art::resolveMediaOverlayInfo(odysseyVideo, false, /*checkDiskCache=*/true);
    CHECK(odysseyOv.has_value());
    CHECK(odysseyOv->title == "The Odyssey");
    CHECK(odysseyOv->year.has_value() && *odysseyOv->year == 2026);

    const fs::path wikiDir = media_art::mediaCacheRootDir() / "wiki" / ("movie-" + odysseyHash);
    fs::create_directories(wikiDir);
    std::vector<uint8_t> redPoster(160u * 240u * 4u, 255);
    for (size_t i = 0; i < redPoster.size(); i += 4) {
        redPoster[i + 0] = 220;
        redPoster[i + 1] = 35;
        redPoster[i + 2] = 35;
        redPoster[i + 3] = 255;
    }
    CHECK(writePngFileAtomic(wikiDir / "poster.png", redPoster.data(), 160, 240));
    gStubExtractedScene.width = 320;
    gStubExtractedScene.height = 180;
    gStubExtractedScene.isThumbnail = true;
    gStubExtractedScene.rgba.assign(320u * 180u * 4u, 255);
    for (size_t i = 0; i < gStubExtractedScene.rgba.size(); i += 4) {
        gStubExtractedScene.rgba[i + 0] = 35;
        gStubExtractedScene.rgba[i + 1] = 175;
        gStubExtractedScene.rgba[i + 2] = 85;
        gStubExtractedScene.rgba[i + 3] = 255;
    }
    const platform::RgbaBitmap movieCard = media_art::tryLoadLocalOrCachedMediaArt(
            odysseyVideo, false, MediaArtMode::LandscapeCard, 512, false);
    gStubExtractedScene = {};
    CHECK(!movieCard.rgba.empty() && movieCard.width == 512 && movieCard.height == 288);
    CHECK(fs::is_regular_file(wikiDir / "video_scene.png"));
    // Top-left inside mini-poster should be reddish; right side should be the green extracted video scene.
    const size_t posterPx = (40u * 512u + 40u) * 4u;
    const size_t scenePx = (144u * 512u + 420u) * 4u;
    CHECK(movieCard.rgba[posterPx + 0] > 180 && movieCard.rgba[posterPx + 1] < 80);
    CHECK(movieCard.rgba[scenePx + 1] > 140 && movieCard.rgba[scenePx + 0] < 80);

    // Folder preview helper reuses cached video_scene.png (Landscape) or poster.png (Poster) with zero FFmpeg.
    const platform::RgbaBitmap folderPrevLand = media_art::tryLoadCachedMediaArtForFolderPreview(
            odysseyVideo, MediaArtMode::LandscapeCard, 512);
    CHECK(!folderPrevLand.rgba.empty() && folderPrevLand.width == 320 && folderPrevLand.height == 180);
    const platform::RgbaBitmap folderPrevPost = media_art::tryLoadCachedMediaArtForFolderPreview(
            odysseyVideo, MediaArtMode::MoviePoster, 512);
    CHECK(!folderPrevPost.rgba.empty() && folderPrevPost.width == 160 && folderPrevPost.height == 240);
    CHECK(media_art::tryLoadCachedMediaArtForFolderPreview(
            gRoot / "uncached_clip.mp4", MediaArtMode::LandscapeCard, 512).rgba.empty());

    // 5. Smart video scene frame scoring prefers rich scenes with subjects over black/text/flat/white frames.
    const int sw = 160, sh = 90;
    std::vector<uint8_t> blackFrame(static_cast<size_t>(sw) * sh * 4u, 0);
    std::vector<uint8_t> whiteFrame(static_cast<size_t>(sw) * sh * 4u, 252);
    std::vector<uint8_t> flatFrame(static_cast<size_t>(sw) * sh * 4u, 0);
    std::vector<uint8_t> textCard(static_cast<size_t>(sw) * sh * 4u, 0);
    std::vector<uint8_t> richScene(static_cast<size_t>(sw) * sh * 4u, 0);
    std::vector<uint8_t> letterboxScene(static_cast<size_t>(sw) * sh * 4u, 0);
    for (int y = 0; y < sh; y++) {
        for (int x = 0; x < sw; x++) {
            const size_t o = (static_cast<size_t>(y) * sw + x) * 4u;
            blackFrame[o + 3] = 255;
            whiteFrame[o + 3] = 255;
            flatFrame[o + 0] = 60; flatFrame[o + 1] = 90; flatFrame[o + 2] = 140; flatFrame[o + 3] = 255;
            // White text pixels on pure black background.
            const bool isText = (y >= 38 && y <= 50 && x >= 35 && x <= 125 && ((x + y) % 5 == 0));
            textCard[o + 0] = isText ? 245 : 4;
            textCard[o + 1] = isText ? 245 : 4;
            textCard[o + 2] = isText ? 245 : 4;
            textCard[o + 3] = 255;
            // Rich colorful outdoor scene + localized warm skin-tone portrait subject on center-right.
            const bool inSubject = (x >= 88 && x <= 126 && y >= 18 && y <= 62);
            uint8_t r = 0, g = 0, b = 0;
            if (inSubject) {
                r = static_cast<uint8_t>(192 + ((x * 3 + y) % 24));
                g = static_cast<uint8_t>(138 + ((x + y * 2) % 20));
                b = static_cast<uint8_t>(104 + ((x + y) % 16));
            } else if (y < 42) {
                r = static_cast<uint8_t>(75 + (x % 35));
                g = static_cast<uint8_t>(135 + ((x * 2 + y) % 45));
                b = static_cast<uint8_t>(195 + (y % 30));
            } else {
                r = static_cast<uint8_t>(65 + ((x * 5 + y * 3) % 55));
                g = static_cast<uint8_t>(115 + ((x * 3 + y * 7) % 65));
                b = static_cast<uint8_t>(55 + ((x + y * 5) % 45));
            }
            richScene[o + 0] = r; richScene[o + 1] = g; richScene[o + 2] = b; richScene[o + 3] = 255;
            const bool inBar = (y < 10 || y >= sh - 10);
            letterboxScene[o + 0] = inBar ? 2 : r;
            letterboxScene[o + 1] = inBar ? 2 : g;
            letterboxScene[o + 2] = inBar ? 2 : b;
            letterboxScene[o + 3] = 255;
        }
    }
    const float scBlack = media::scoreVideoSceneFrame(blackFrame.data(), sw, sh);
    const float scWhite = media::scoreVideoSceneFrame(whiteFrame.data(), sw, sh);
    const float scFlat = media::scoreVideoSceneFrame(flatFrame.data(), sw, sh);
    const float scText = media::scoreVideoSceneFrame(textCard.data(), sw, sh);
    const float scRich = media::scoreVideoSceneFrame(richScene.data(), sw, sh);
    const float scLetter = media::scoreVideoSceneFrame(letterboxScene.data(), sw, sh);
    CHECK(scRich > scBlack + 60.0f);
    CHECK(scRich > scWhite + 40.0f);
    CHECK(scRich > scFlat + 35.0f);
    CHECK(scRich > scText + 50.0f);
    CHECK(scLetter > scText + 40.0f);
}

void engineeringReviewFixesTests() {
    // 1. Patch-only folder settings: concurrent Explorer and Image Viewer updates don't clobber each other.
    {
        const fs::path folder = gRoot / "settings-patch-test";
        fs::create_directories(folder);
        CHECK(SettingsStore::updateForFolder(folder, [](AppSettings& s) { s.blackBackground = true; }));
        CHECK(SettingsStore::updateForFolder(folder, [](AppSettings& s) { s.thumbCaptionsVisible = false; }));
        CHECK(SettingsStore::updateForFolder(folder, [](AppSettings& s) { s.onlineMediaArt = false; }));
        const AppSettings loaded = SettingsStore::loadForFolder(folder);
        CHECK(loaded.blackBackground);
        CHECK(!loaded.thumbCaptionsVisible);
        CHECK(!loaded.onlineMediaArt);

        // New folders default onlineMediaArt to true.
        const fs::path freshFolder = gRoot / "settings-fresh-default";
        fs::create_directories(freshFolder);
        CHECK(SettingsStore::loadForFolder(freshFolder).onlineMediaArt);
    }

    // 2. Strict video media interrogator: never guesses movies from yearless names, 1080p tags, dates, or portrait clips.
    {
        CHECK(!media_art::interrogateVideoMedia(gRoot / "Client Strategy Meeting.mp4", false).valid());
        CHECK(!media_art::interrogateVideoMedia(gRoot / "Quarterly Review 1080p.mp4", false).valid());
        CHECK(!media_art::interrogateVideoMedia(gRoot / "Meeting 2025-04-12.mp4", false).valid());
        CHECK(!media_art::interrogateVideoMedia(gRoot / "Demo_20250412.mkv", false).valid());
        CHECK(!media_art::interrogateVideoMedia(gRoot / "Inception (2010).mp4", false, 9.0f / 16.0f).valid());

        const auto validMovie = media_art::interrogateVideoMedia(gRoot / "Inception (2010).mp4", false, 16.0f / 9.0f);
        CHECK(validMovie.valid());
        CHECK(validMovie.kind == media_art::MediaQueryKind::Movie);
        CHECK(validMovie.title == "Inception");
        CHECK(validMovie.year.has_value() && *validMovie.year == 2010);

        const fs::path movieFolder = gRoot / "interrogate-folders" / "Dune (2021)";
        fs::create_directories(movieFolder);
        writeText(movieFolder / "movie.mkv", "dummy");
        const auto folderMovie = media_art::interrogateVideoMedia(movieFolder / "movie.mkv", false);
        CHECK(folderMovie.valid() && folderMovie.title == "Dune" && folderMovie.year == std::optional<int>(2021));

        const fs::path workFolder = gRoot / "interrogate-folders" / "Client Strategy";
        fs::create_directories(workFolder);
        writeText(workFolder / "movie.mkv", "dummy");
        CHECK(!media_art::interrogateVideoMedia(workFolder / "movie.mkv", false).valid());
    }

    // 3. Embedded PNG source stamp catches files replaced with an older original at the same path.
    {
        const fs::path src = gRoot / "stamp-older-src.bin";
        const fs::path thumb = gRoot / "stamp-older-thumb.png";
        writeText(src, "newer-file-contents");
        const auto newerTime = fs::last_write_time(src);
        const file_utils::FileStamp stampNew = file_utils::readFileStamp(src);
        CHECK(stampNew.valid);

        std::vector<uint8_t> px(16u * 16u * 4u, 255);
        CHECK(writePngFileAtomic(thumb, px.data(), 16, 16, stampNew));
        const file_utils::FileStamp readBack = readPngFileStamp(thumb);
        CHECK(readBack.valid && readBack == stampNew);

        // Replace source with an older original (older mtime + different size).
        writeText(src, "older");
        fs::last_write_time(src, newerTime - std::chrono::hours(48));
        const file_utils::FileStamp stampOld = file_utils::readFileStamp(src);
        CHECK(stampOld.valid && stampOld != readBack);
    }

    // 4. Renaming a folder rewrites descendant favorites (including nested subfolders) without touching sibling prefixes.
    {
        fs::remove(FavoritesStore::filePath());
        const fs::path albumA = gRoot / "fav-rename" / "Album";
        const fs::path albumNested = albumA / "Day 2";
        const fs::path albumSibling = gRoot / "fav-rename" / "Album2";
        const fs::path albumB = gRoot / "fav-rename" / "Renamed Album";
        fs::create_directories(albumNested);
        fs::create_directories(albumSibling);
        const fs::path f1 = albumA / "one.jpg";
        const fs::path f2 = albumNested / "two.png";
        const fs::path fSib = albumSibling / "keep.jpg";
        writeText(f1, "1");
        writeText(f2, "2");
        writeText(fSib, "3");

        FavoritesStore favs;
        favs.load();
        CHECK(favs.toggle(f1) == std::optional<bool>(true));
        CHECK(favs.toggle(f2) == std::optional<bool>(true));
        CHECK(favs.toggle(fSib) == std::optional<bool>(true));

        fs::rename(albumA, albumB);
        CHECK(favs.renameDirectory(albumA, albumB) == 2u);
        CHECK(!favs.contains(f1));
        CHECK(!favs.contains(f2));
        CHECK(favs.contains(albumB / "one.jpg"));
        CHECK(favs.contains(albumB / "Day 2" / "two.png"));
        CHECK(favs.contains(fSib));

        // Direct in-memory sibling sync and stamp-based reloadIfChanged (even with unchanged mtime).
        FavoritesStore sibling;
        sibling.syncFrom(favs);
        CHECK(sibling.contains(albumB / "one.jpg"));
        CHECK(!sibling.reloadIfChanged());

        const auto savedMtime = fs::last_write_time(FavoritesStore::filePath());
        CHECK(favs.toggle(fSib) == std::optional<bool>(false));
        fs::last_write_time(FavoritesStore::filePath(), savedMtime);  // Simulate same NTFS clock tick!
        CHECK(sibling.reloadIfChanged());
        CHECK(!sibling.contains(fSib));
    }

    // 5. Oversized multi-frame GIF (>256 MiB expanded) falls back cleanly to a single still frame.
    {
        // Construct a minimal valid GIF89a with logical screen 1280x720 and 100 1x1 image frames
        // (~352 MiB if all frames were expanded to RGBA8888).
        std::vector<uint8_t> gif;
        const char hdr[6] = {'G', 'I', 'F', '8', '9', 'a'};
        gif.insert(gif.end(), hdr, hdr + 6);
        const uint16_t w = 1280, h = 720;
        gif.push_back(static_cast<uint8_t>(w & 0xFF));
        gif.push_back(static_cast<uint8_t>(w >> 8));
        gif.push_back(static_cast<uint8_t>(h & 0xFF));
        gif.push_back(static_cast<uint8_t>(h >> 8));
        gif.push_back(0x80);  // Global Color Table flag, 2 entries
        gif.push_back(0x00);  // Background index
        gif.push_back(0x00);  // Aspect ratio
        // 2-entry RGB GCT (6 bytes)
        gif.insert(gif.end(), {255, 0, 0, 0, 0, 255});
        for (int i = 0; i < 100; i++) {
            // Minimal 1x1 Image Descriptor + LZW stream for 1 pixel (index 0)
            gif.push_back(0x2C);
            gif.insert(gif.end(), {0, 0, 0, 0, 1, 0, 1, 0, 0x00});
            gif.push_back(0x02);  // LZW minimum code size = 2
            gif.push_back(0x02);  // Sub-block length = 2
            gif.push_back(0x4C);  // Clear(4), pixel 0, EOI(5)
            gif.push_back(0x01);
            gif.push_back(0x00);  // Block terminator
        }
        gif.push_back(0x3B);  // Trailer

        const fs::path gifPath = gRoot / "oversized-anim.gif";
        {
            std::ofstream out(gifPath, std::ios::binary);
            out.write(reinterpret_cast<const char*>(gif.data()), static_cast<std::streamsize>(gif.size()));
        }
        LoadedImage decoded = decodeImageFile(gifPath, /*decodeAnimation=*/true);
        CHECK(decoded.pixels != nullptr);
        CHECK(decoded.width == 1280 && decoded.height == 720);
        CHECK(!decoded.animation.has_value());
    }
}

void contextMenuClassificationAndBuildTests() {
    auto findItemByLabel = [](const std::vector<UiMenuItem>& items, const std::string& label) -> const UiMenuItem* {
        for (const UiMenuItem& it : items) {
            if (!it.isSeparator && it.label == label) return &it;
        }
        return nullptr;
    };
    auto findItemByAction = [](const std::vector<UiMenuItem>& items, const ExplorerContextAction act) -> const UiMenuItem* {
        const int id = static_cast<int>(act);
        for (const UiMenuItem& it : items) {
            if (!it.isSeparator && it.actionId == id) return &it;
            if (it.hasSubmenu()) {
                for (const UiMenuItem& sub : it.submenu) {
                    if (!sub.isSeparator && sub.actionId == id) return &sub;
                }
            }
        }
        return nullptr;
    };

    const fs::path workDir = gRoot / "ctx_menu_test";
    fs::create_directories(workDir / "SubA");
    fs::create_directories(workDir / "SubB");
    {
        std::ofstream(workDir / "photo.png") << "png";
        std::ofstream(workDir / "photo2.jpg") << "jpg";
        std::ofstream(workDir / "notes.txt") << "txt";
        std::ofstream(workDir / "pack.zip") << "zip";
        std::ofstream(workDir / "pack2.7z") << "7z";
    }

    // 1. Empty space -> empty/none
    {
        ExplorerContextMenuRequest req;
        const auto cls = ExplorerContextMenu::classify(req);
        CHECK(cls.tag == "empty/none");
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "empty/none");
        CHECK(findItemByAction(m.items, ExplorerContextAction::NewFolder) != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::RefreshFolder) != nullptr);
    }

    // 2. Single folder -> folder/single
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "SubA"};
        req.singleIsFolder = true;
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "folder/single");
        CHECK(findItemByAction(m.items, ExplorerContextAction::Open) != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::OpenInNewTab) != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::OpenInNewWindow) != nullptr);
        CHECK(findItemByLabel(m.items, "Send to") != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::CompressToZip) != nullptr);
    }

    // 3. Single image (Explorer View & Image View) -> image/single
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "photo.png"};
        req.inImageView = true;
        req.canTransform = true;
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "image/single");
        CHECK(findItemByAction(m.items, ExplorerContextAction::CopyImage) != nullptr);
        CHECK(findItemByLabel(m.items, "Size") != nullptr);
        CHECK(findItemByLabel(m.items, "Transform") != nullptr);
        CHECK(findItemByLabel(m.items, "Slideshow") != nullptr);
        CHECK(findItemByLabel(m.items, "Send to") != nullptr);
        CHECK(findItemByLabel(m.items, "Decompress") == nullptr);
    }

    // 4. Single archive -> archive/single with Decompress > submenu
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "pack.zip"};
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "archive/single");
        const UiMenuItem* decomp = findItemByLabel(m.items, "Decompress");
        CHECK(decomp != nullptr && decomp->hasSubmenu());
        CHECK(findItemByAction(m.items, ExplorerContextAction::ExtractHere) != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::ExtractToSubfolder) != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::ExtractToPrompt) != nullptr);
    }

    // 5. Multiple archives -> archive/multi with Decompress > submenu
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "pack.zip", workDir / "pack2.7z"};
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "archive/multi");
        CHECK(findItemByLabel(m.items, "Decompress") != nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::CompressToZip) != nullptr);
    }

    // 6. Multiple folders -> folder/multi
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "SubA", workDir / "SubB"};
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "folder/multi");
        CHECK(findItemByAction(m.items, ExplorerContextAction::CompressToZip) != nullptr);
    }

    // 7. Multiple images -> image/multi
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "photo.png", workDir / "photo2.jpg"};
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "image/multi");
        CHECK(findItemByLabel(m.items, "Decompress") == nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::CompressToZip) != nullptr);
    }

    // 8. Mixed types -> any/multi
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "photo.png", workDir / "notes.txt"};
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "any/multi");
        CHECK(findItemByLabel(m.items, "Decompress") == nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::CompressToZip) != nullptr);
    }

    // 9. Single text file -> text/single (standard file menu, no Decompress)
    {
        ExplorerContextMenuRequest req;
        req.selectedPaths = {workDir / "notes.txt"};
        const UiMenuModel m = ExplorerContextMenu::build(req);
        CHECK(m.footerTag == "text/single");
        CHECK(findItemByLabel(m.items, "Decompress") == nullptr);
        CHECK(findItemByAction(m.items, ExplorerContextAction::CompressToZip) != nullptr);
    }
}

void compressedFileRoundTripAndSafetyTests() {
    // 1. Default extract folder naming & Zip-Slip path traversal guard
    CHECK(CompressedFile::defaultExtractFolderName("C:/tmp/photos.zip") == "photos");
    CHECK(CompressedFile::defaultExtractFolderName("C:/tmp/backup.tar.gz") == "backup");
    CHECK(CompressedFile::defaultExtractFolderName("C:/tmp/release.tar.zst") == "release");
    CHECK(CompressedFile::isSupportedArchive("test.zip"));
    CHECK(CompressedFile::isSupportedArchive("test.7z"));
    CHECK(CompressedFile::isSupportedArchive("test.rar"));
    CHECK(CompressedFile::isSupportedArchive("test.tar.xz"));
    CHECK(!CompressedFile::isSupportedArchive("photo.png"));

    const fs::path safeRoot = gRoot / "zipslip_root";
    fs::create_directories(safeRoot);
    CHECK(CompressedFile::safeResolveEntryPath(safeRoot, "ok/file.txt").has_value());
    CHECK(!CompressedFile::safeResolveEntryPath(safeRoot, "../escape.txt").has_value());
    CHECK(!CompressedFile::safeResolveEntryPath(safeRoot, "a/../../escape.txt").has_value());
    CHECK(!CompressedFile::safeResolveEntryPath(safeRoot, "/etc/passwd").has_value());
    CHECK(!CompressedFile::safeResolveEntryPath(safeRoot, "C:\\Windows\\evil.txt").has_value());
    CHECK(!CompressedFile::safeResolveEntryPath(safeRoot, "\\\\server\\share\\evil.txt").has_value());

    // 2. Build sample source files + nested folder
    const fs::path srcDir = gRoot / "arc_src";
    fs::create_directories(srcDir / "nested" / "deep");
    {
        std::ofstream(srcDir / "hello.txt", std::ios::binary) << "Hello epsydo archive!";
        std::ofstream(srcDir / "nested" / "deep" / "data.bin", std::ios::binary) << std::string(4096, 'Z');
    }

    // 3. ZipFile (libzip) compress -> extract round-trip
    {
        const fs::path zipPath = gRoot / "roundtrip.zip";
        std::unique_ptr<CompressedFile> writer = CompressedFile::open(zipPath);
        CHECK(writer != nullptr && std::string(writer->backendName()) == "libzip");

        std::string err;
        ArchiveProgressCallbacks cb;
        size_t progressCalls = 0;
        cb.onProgress = [&](size_t, size_t, const std::string&) { progressCalls++; };

        CHECK(writer->compress({srcDir / "hello.txt", srcDir / "nested"}, cb, err));
        CHECK(err.empty());
        CHECK(fs::exists(zipPath));
        CHECK(progressCalls > 0);

        const fs::path outDir = gRoot / "zip_out";
        std::unique_ptr<CompressedFile> reader = CompressedFile::open(zipPath);
        CHECK(reader != nullptr && std::string(reader->backendName()) == "libzip");
        CHECK(reader->extractTo(outDir, cb, err));
        CHECK(err.empty());

        std::ifstream f1(outDir / "hello.txt", std::ios::binary);
        std::string s1((std::istreambuf_iterator<char>(f1)), std::istreambuf_iterator<char>());
        CHECK(s1 == "Hello epsydo archive!");

        std::ifstream f2(outDir / "nested" / "deep" / "data.bin", std::ios::binary);
        std::string s2((std::istreambuf_iterator<char>(f2)), std::istreambuf_iterator<char>());
        CHECK(s2 == std::string(4096, 'Z'));
    }

    // 4. LibArchiveFile (.tar.gz) compress -> extract round-trip
    {
        const fs::path tarGzPath = gRoot / "roundtrip.tar.gz";
        std::unique_ptr<CompressedFile> writer = CompressedFile::open(tarGzPath);
        CHECK(writer != nullptr && std::string(writer->backendName()) == "libarchive");

        std::string err;
        ArchiveProgressCallbacks cb;
        CHECK(writer->compress({srcDir / "hello.txt", srcDir / "nested"}, cb, err));
        CHECK(err.empty());
        CHECK(fs::exists(tarGzPath));

        const fs::path outDir = gRoot / "targz_out";
        std::unique_ptr<CompressedFile> reader = CompressedFile::open(tarGzPath);
        CHECK(reader != nullptr && std::string(reader->backendName()) == "libarchive");
        CHECK(reader->extractTo(outDir, cb, err));
        CHECK(err.empty());

        std::ifstream f1(outDir / "hello.txt", std::ios::binary);
        std::string s1((std::istreambuf_iterator<char>(f1)), std::istreambuf_iterator<char>());
        CHECK(s1 == "Hello epsydo archive!");

        std::ifstream f2(outDir / "nested" / "deep" / "data.bin", std::ios::binary);
        std::string s2((std::istreambuf_iterator<char>(f2)), std::istreambuf_iterator<char>());
        CHECK(s2 == std::string(4096, 'Z'));
    }
}

void uiControlAndContainerLayoutTests() {
    // Semantic UiIcon glyph resolution.
    CHECK(uiIconFluentGlyph(UiIcon::None) == 0);
    CHECK(uiIconFluentGlyph(UiIcon::Add) == 0xE710);
    CHECK(uiIconFluentGlyph(UiIcon::Close) == 0xE8BB);
    CHECK(uiIconFluentGlyph(UiIcon::Check) == 0xE73E);

    // BoxLayout (Horizontal with fixed + flex children + hit-testing).
    {
        UiControl bar;
        bar.setLayoutManager(std::make_unique<BoxLayout>(bar, UiAxis::Horizontal, 4.0f, 10.0f));
        auto* left = bar.emplaceChild<UiControl>();
        left->setSizeHint({40.0f, 20.0f});
        auto* middle = bar.emplaceChild<UiControl>();
        middle->setSizeHint({0.0f, 20.0f, 0.0f, 0.0f, 1e9f, 1e9f, 1.0f});
        auto* right = bar.emplaceChild<UiControl>();
        right->setSizeHint({60.0f, 20.0f});

        LayoutContext ctx;
        ctx.bounds = {0.0f, 0.0f, 300.0f, 40.0f};
        ctx.dpiScale = 1.0f;
        bar.layout(ctx);

        // Usable width: 300 - 20 (pad) - 8 (2 gaps) = 272 -> middle gets 272 - 100 = 172.
        CHECK(std::abs(left->bounds().x0 - 10.0f) < 0.01f);
        CHECK(std::abs(left->bounds().width() - 40.0f) < 0.01f);
        CHECK(std::abs(middle->bounds().x0 - 54.0f) < 0.01f);
        CHECK(std::abs(middle->bounds().width() - 172.0f) < 0.01f);
        CHECK(std::abs(right->bounds().x0 - 230.0f) < 0.01f);
        CHECK(std::abs(right->bounds().width() - 60.0f) < 0.01f);
        CHECK(bar.hitTest(25.0f, 20.0f) == left);
        CHECK(bar.hitTest(120.0f, 20.0f) == middle);
        CHECK(bar.hitTest(260.0f, 20.0f) == right);
        right->setVisible(false);
        CHECK(bar.hitTest(260.0f, 20.0f) == &bar);
    }

    // DockLayout (Top + Bottom + Fill).
    {
        UiControl root;
        auto dock = std::make_unique<DockLayout>(root, 0.0f, 1.0f);
        DockLayout* dockPtr = dock.get();
        root.setLayoutManager(std::move(dock));

        auto* top = root.emplaceChild<UiControl>();
        top->setSizeHint({0.0f, 38.0f});
        dockPtr->setDock(top, UiDock::Top);

        auto* bottom = root.emplaceChild<UiControl>();
        bottom->setSizeHint({0.0f, 26.0f});
        dockPtr->setDock(bottom, UiDock::Bottom);

        auto* body = root.emplaceChild<UiControl>();
        dockPtr->setDock(body, UiDock::Fill);

        LayoutContext ctx;
        ctx.bounds = {0.0f, 0.0f, 800.0f, 600.0f};
        ctx.dpiScale = 1.0f;
        root.layout(ctx);

        CHECK(std::abs(top->bounds().y0 - 0.0f) < 0.01f && std::abs(top->bounds().y1 - 38.0f) < 0.01f);
        CHECK(std::abs(bottom->bounds().y0 - 574.0f) < 0.01f && std::abs(bottom->bounds().y1 - 600.0f) < 0.01f);
        CHECK(std::abs(body->bounds().y0 - 39.0f) < 0.01f && std::abs(body->bounds().y1 - 573.0f) < 0.01f);
    }

    // SplitLayout (normal split + narrow collapse).
    {
        UiControl splitHost;
        auto split = std::make_unique<SplitLayout>(splitHost, UiAxis::Horizontal);
        SplitLayout* splitPtr = split.get();
        splitPtr->splitPosDip = 200.0f;
        splitPtr->minFirstDip = 140.0f;
        splitPtr->collapseBelowDip = 420.0f;
        splitHost.setLayoutManager(std::move(split));

        auto* nav = splitHost.emplaceChild<UiControl>();
        auto* content = splitHost.emplaceChild<UiControl>();

        LayoutContext wide;
        wide.bounds = {0.0f, 0.0f, 1000.0f, 500.0f};
        wide.dpiScale = 1.0f;
        splitHost.layout(wide);
        CHECK(!splitPtr->isCollapsed());
        CHECK(std::abs(nav->bounds().width() - 200.0f) < 0.01f);
        CHECK(std::abs(content->bounds().x0 - 201.0f) < 0.01f);
        CHECK(splitPtr->splitterRect().valid());

        LayoutContext narrow;
        narrow.bounds = {0.0f, 0.0f, 360.0f, 500.0f};
        narrow.dpiScale = 1.0f;
        splitHost.layout(narrow);
        CHECK(splitPtr->isCollapsed());
        CHECK(!nav->bounds().valid());
        CHECK(std::abs(content->bounds().width() - 360.0f) < 0.01f);
        CHECK(!splitPtr->splitterRect().valid());
    }

    // UiInputRouter (hover/leave, pointer capture, focus key routing, scroll bubbling).
    {
        struct TestControl : UiControl {
            int moves = 0, downs = 0, ups = 0, leaves = 0, scrolls = 0, keys = 0;
            bool handleScroll = false;
            platform::CursorShape shape = platform::CursorShape::Arrow;
            platform::CursorShape cursorShape() const override { return shape; }
            bool onMouseMove(float, float) override { moves++; return true; }
            bool onMouseDown(float, float, int, int) override { downs++; return true; }
            bool onMouseUp(float, float, int, int) override { ups++; return true; }
            void onMouseLeave() override { leaves++; }
            bool onScroll(float, float) override { scrolls++; return handleScroll; }
            bool onKey(int, int, int, int) override { keys++; return true; }
        };

        TestControl root;
        root.handleScroll = true;
        auto* btn = root.emplaceChild<TestControl>();
        btn->shape = platform::CursorShape::Hand;
        btn->setFocusable(true);
        btn->setTooltip("Click me");
        btn->setAccessibleName("Action Button");
        CHECK(btn->tooltip() == "Click me");
        CHECK(btn->accessibleName() == "Action Button");
        root.setBounds({0.0f, 0.0f, 200.0f, 100.0f});
        btn->setBounds({10.0f, 10.0f, 60.0f, 40.0f});

        UiInputRouter router;
        router.setRoot(&root);
        root.bindEventContext(&router, nullptr);

        router.dispatchMouseMove(nullptr, 25.0f, 25.0f);
        CHECK(router.hovered() == btn);
        CHECK(btn->hovered() && !root.hovered());
        CHECK(router.desiredCursor() == platform::CursorShape::Hand);
        CHECK(btn->moves == 1);

        // Scroll bubbles from btn -> root when btn declines.
        CHECK(router.dispatchScroll(nullptr, 0.0f, 1.0f));
        CHECK(btn->scrolls == 1 && root.scrolls == 1);

        // Pointer capture keeps events going to btn even outside btn's bounds.
        router.dispatchMouseDown(nullptr, 25.0f, 25.0f, 0, 0);
        CHECK(btn->pressed());
        router.capturePointer(btn);
        router.dispatchMouseMove(nullptr, 150.0f, 80.0f);
        CHECK(btn->moves == 2 && btn->leaves == 0);
        router.releasePointer(btn);
        router.dispatchMouseUp(nullptr, 150.0f, 80.0f, 0, 0);
        CHECK(!btn->pressed());
        CHECK(btn->ups == 1 && btn->leaves == 1 && router.hovered() == &root);
        CHECK(!btn->hovered() && root.hovered());
        CHECK(router.desiredCursor() == platform::CursorShape::Arrow);

        // Focus routes keyboard events directly to focused control and syncs focused() flag.
        router.setFocus(btn);
        CHECK(btn->focused());
        CHECK(router.dispatchKey(nullptr, 65, 0, 1, 0));
        CHECK(btn->keys == 1);
        btn->setSelected(true);
        CHECK(btn->selected());

        // Disabling a focused control automatically clears focus and blocks hover/click/focus.
        btn->setEnabled(false);
        CHECK(!btn->focused() && router.focused() == nullptr);
        router.setFocus(btn);
        CHECK(router.focused() == nullptr);
        router.dispatchMouseMove(nullptr, 25.0f, 25.0f);
        CHECK(router.hovered() == nullptr && !btn->hovered());
        CHECK(!router.dispatchMouseDown(nullptr, 25.0f, 25.0f, 0, 0));
        btn->setEnabled(true);

        // Focus traversal (focusNext / focusPrev) skips disabled, hidden, non-focusable, and disabled-parent controls,
        // and respects tabIndex ordering.
        auto* disabledBtn = root.emplaceChild<TestControl>();
        disabledBtn->setFocusable(true);
        disabledBtn->setEnabled(false);

        auto* hiddenBtn = root.emplaceChild<TestControl>();
        hiddenBtn->setFocusable(true);
        hiddenBtn->setVisible(false);

        auto* nonFocusable = root.emplaceChild<TestControl>();
        nonFocusable->setFocusable(false);

        auto* disabledGroup = root.emplaceChild<UiPanel>();
        auto* childInDisabledGroup = disabledGroup->emplaceChild<TestControl>();
        childInDisabledGroup->setFocusable(true);
        disabledGroup->setEnabled(false);
        CHECK(!childInDisabledGroup->isEffectivelyEnabled());
        CHECK(!childInDisabledGroup->canReceiveFocus());

        auto* secondBtn = root.emplaceChild<TestControl>();
        secondBtn->setFocusable(true);
        secondBtn->setTabIndex(1);

        auto* firstByTabIndex = root.emplaceChild<TestControl>();
        firstByTabIndex->setFocusable(true);
        firstByTabIndex->setTabIndex(-1);

        router.clearFocus();
        CHECK(router.focusNext() == firstByTabIndex);
        CHECK(router.focusNext() == btn);
        CHECK(router.focusNext() == secondBtn);
        CHECK(router.focusNext() == firstByTabIndex);  // wraps around
        CHECK(router.focusPrev() == secondBtn);
        CHECK(router.focusPrev() == btn);
        CHECK(router.focusPrev() == firstByTabIndex);
        router.clearFocus();
        CHECK(!firstByTabIndex->focused());
    }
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
            {"unified sorting and ascending/descending directions", unifiedSortingAndDirections},
            {"settings persist sort direction cleanly", settingsSortDirectionPersistence},
            {"media art title parsing, compositing, and settings", mediaTitleParsingAndCompositing},
            {"folder refresh, mixed delete prompt, and file stamp checks", reviewRegressionChecks},
            {"TV overlay title casing and cached service lookup", tvOverlayTitleCasingAndResolution},
            {"engineering review fixes (settings, media interrogator, stamps, favorites, GIF)", engineeringReviewFixesTests},
            {"context menu classification and type-aware building", contextMenuClassificationAndBuildTests},
            {"compressed file (libzip + libarchive) round-trip and Zip-Slip safety", compressedFileRoundTripAndSafetyTests},
            {"UiControl, UiIcon, and container LayoutManagers (Box, Dock, Split)", uiControlAndContainerLayoutTests},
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
