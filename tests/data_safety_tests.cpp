// Tests for the code that can lose user data: selecting, deleting, favorites, settings, PATH edits and
// similar-image cleanup.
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
#include "../src/media_art.h"
#include "../src/media_decode.h"
#include "../src/settings.h"
#include "../src/similar_images.h"

// Included as source to reach the PATH functions, which are private to this file.
#include "../src/install.cpp"

// Lightweight stubs so epsydo_tests can link src/media_art.cpp without FFmpeg or ThumbGenerator.
namespace {
float gStubVideoDisplayAspect = 16.0f / 9.0f;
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
