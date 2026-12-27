// Tests for the code that can lose user data: deleting, favorites, settings, PATH edits and similar-image cleanup.
// Build and run with `./build.sh --test`.
//
// USERPROFILE and HKEY_CURRENT_USER are redirected first, so your real ~/.epsydo and registry are not touched.
// The Recycle Bin is the real one: each run leaves a few tiny "epsydo-test-*" items in it.
// Set EPSYDO_TEST_NO_BIN_DIR to a folder without a Recycle Bin (build.sh uses a WSL path) to test that case.

#include "../src/favorites.h"
#include "../src/file_utils.h"
#include "../src/settings.h"
#include "../src/similar_images.h"

// Included as source to reach the PATH functions, which are private to this file.
#include "../src/install.cpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>

namespace fs = std::filesystem;
using platform::RecycleOutcome;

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

void recyclingALinkKeepsTheRealFolder() {
    const fs::path target = gRoot / "real-folder";
    const fs::path link = gRoot / "epsydo-test-link";
    writeText(target / "keep.txt", "keep");
    CHECK(makeJunction(link, target));

    std::string error;
    CHECK(platform::recycleFileToTrash(nullptr, link, error) == RecycleOutcome::Recycled);
    CHECK(!file_utils::pathEntryExists(link));
    CHECK(readText(target / "keep.txt") == "keep");
}

void recyclingFilesAndFoldersWorks() {
    std::string error;
    const fs::path folder = gRoot / "epsydo-test-folder";
    writeText(folder / "sub" / "x.txt", "x");
    CHECK(platform::recycleFileToTrash(nullptr, folder, error) == RecycleOutcome::Recycled);
    CHECK(!fs::exists(folder));

    const std::vector<fs::path> files = {gRoot / "epsydo-test-1.txt", gRoot / "epsydo-test-2.txt", gRoot / "gone.txt"};
    writeText(files[0], "1");
    writeText(files[1], "2");
    size_t recycled = 0;
    platform::BatchRecycleCallbacks callbacks;
    callbacks.onItemFinished = [&](size_t, const fs::path&, const RecycleOutcome outcome, const std::string&) {
        if (outcome == RecycleOutcome::Recycled) recycled++;
    };
    platform::recycleFilesToTrash(nullptr, files, callbacks);
    CHECK(recycled == 3);
    CHECK(!fs::exists(files[0]));
    CHECK(!fs::exists(files[1]));

    CHECK(platform::recycleFileToTrash(nullptr, {}, error) == RecycleOutcome::Failed);
}

void nothingIsDeletedWithoutARecycleBin() {
    const wchar_t* dir = _wgetenv(L"EPSYDO_TEST_NO_BIN_DIR");
    if (dir == nullptr || *dir == L'\0') {
        std::printf("    skipped: EPSYDO_TEST_NO_BIN_DIR is not set\n");
        return;
    }
    const std::vector<fs::path> files = {fs::path(dir) / "one.txt", fs::path(dir) / "two.txt"};
    for (const fs::path& f : files) writeText(f, "keep");

    std::string error;
    CHECK(platform::recycleFileToTrash(nullptr, files[0], error) == RecycleOutcome::NoRecycleBin);
    CHECK(!error.empty());

    size_t blocked = 0;
    platform::BatchRecycleCallbacks callbacks;
    callbacks.onItemFinished = [&](size_t, const fs::path&, const RecycleOutcome outcome, const std::string&) {
        if (outcome == RecycleOutcome::NoRecycleBin) blocked++;
    };
    platform::recycleFilesToTrash(nullptr, files, callbacks);
    CHECK(blocked == 2);
    for (const fs::path& f : files) CHECK(readText(f) == "keep");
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
            {"recycling a link keeps the real folder", recyclingALinkKeepsTheRealFolder},
            {"recycling files and folders works", recyclingFilesAndFoldersWorks},
            {"nothing is deleted without a Recycle Bin", nothingIsDeletedWithoutARecycleBin},
            {"similar cleanup only takes direct matches", similarCleanupOnlyTakesDirectMatches},
            {"similar cleanup keeps the best copy", similarCleanupKeepsTheBestCopy},
            {"similar ignores bad hashes and different shapes", similarIgnoresBadHashesAndDifferentShapes},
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
