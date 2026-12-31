#include "core/install.hpp"

#include "core/file_utils.hpp"
#include "platform/platform.hpp"

#ifdef _WIN32

#include "platform/win32_raii.hpp"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using file_utils::resolveFullPath;
using file_utils::utf8FromPath;

constexpr wchar_t PROG_ID[] = L"epsydo.Image";
constexpr wchar_t APP_KEY_NAME[] = L"epsydo";
constexpr wchar_t CAPABILITIES_SUBKEY[] = L"Software\\epsydo\\Capabilities";

std::wstring asciiToWide(const std::string_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::wstring toLowerWide(std::wstring text) {
    for (wchar_t& ch : text) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return text;
}

std::wstring trimWide(std::wstring_view view) {
    while (!view.empty() && (view.front() == L' ' || view.front() == L'\t' || view.front() == L'"')) {
        view.remove_prefix(1);
    }
    while (!view.empty() && (view.back() == L' ' || view.back() == L'\t' || view.back() == L'"')) {
        view.remove_suffix(1);
    }
    return std::wstring(view);
}

std::wstring normalizeDirForPathCompare(std::wstring_view entry) {
    std::wstring cleaned = trimWide(entry);
    while (cleaned.size() > 3 && (cleaned.back() == L'\\' || cleaned.back() == L'/')) {
        cleaned.pop_back();
    }
    std::replace(cleaned.begin(), cleaned.end(), L'/', L'\\');
    return toLowerWide(std::move(cleaned));
}

bool isPathInsideDir(const std::filesystem::path& path, const std::filesystem::path& dir) {
    const std::wstring p = normalizeDirForPathCompare(resolveFullPath(path).wstring());
    const std::wstring d = normalizeDirForPathCompare(resolveFullPath(dir).wstring());
    if (p.size() < d.size()) return false;
    if (p.compare(0, d.size(), d) != 0) return false;
    return p.size() == d.size() || p[d.size()] == L'\\';
}

std::filesystem::path currentExecutablePath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) return {};
        if (len < buffer.size() - 1) {
            buffer.resize(len);
            return std::filesystem::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

bool regSetString(HKEY root, const std::wstring& subKey, const wchar_t* valueName,
        const std::wstring& value, const DWORD type = REG_SZ) {
    platform::win32_internal::UniqueRegKey key;
    if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_WRITE, nullptr, key.put(), nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LONG status = RegSetValueExW(key.get(), valueName, 0, type,
            reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    return status == ERROR_SUCCESS;
}

bool regSetEmptyNone(HKEY root, const std::wstring& subKey, const wchar_t* valueName) {
    platform::win32_internal::UniqueRegKey key;
    if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_WRITE, nullptr, key.put(), nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const LONG status = RegSetValueExW(key.get(), valueName, 0, REG_NONE, nullptr, 0);
    return status == ERROR_SUCCESS;
}

// Returns ERROR_SUCCESS, ERROR_FILE_NOT_FOUND if the key or value does not exist, or another error if the
// value may be there but could not be read as text.
LSTATUS regQueryString(HKEY root, const std::wstring& subKey, const wchar_t* valueName, std::wstring& outValue) {
    platform::win32_internal::UniqueRegKey key;
    LSTATUS status = RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, key.put());
    if (status != ERROR_SUCCESS) return status;
    DWORD type = 0;
    DWORD bytes = 0;
    status = RegQueryValueExW(key.get(), valueName, nullptr, &type, nullptr, &bytes);
    if (status != ERROR_SUCCESS) return status;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return ERROR_INVALID_DATATYPE;
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    status = RegQueryValueExW(key.get(), valueName, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes);
    if (status != ERROR_SUCCESS) return status;
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    outValue = std::move(buf);
    return ERROR_SUCCESS;
}

bool regReadString(HKEY root, const std::wstring& subKey, const wchar_t* valueName, std::wstring& outValue) {
    return regQueryString(root, subKey, valueName, outValue) == ERROR_SUCCESS;
}

void regDeleteTreeQuiet(HKEY root, const std::wstring& subKey) {
    RegDeleteTreeW(root, subKey.c_str());
}

void regDeleteValueQuiet(HKEY root, const std::wstring& subKey, const wchar_t* valueName) {
    platform::win32_internal::UniqueRegKey key;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_WRITE, key.put()) == ERROR_SUCCESS) {
        RegDeleteValueW(key.get(), valueName);
    }
}

bool ensureInUserPath(const std::filesystem::path& binDir, bool& addedNew) {
    addedNew = false;
    std::wstring currentPath;
    const LSTATUS readStatus = regQueryString(HKEY_CURRENT_USER, L"Environment", L"Path", currentPath);
    if (readStatus != ERROR_SUCCESS && readStatus != ERROR_FILE_NOT_FOUND) {
        return false;  // There may be a PATH we could not read. Writing now would replace it with only ours.
    }

    const std::wstring targetNorm = normalizeDirForPathCompare(binDir.wstring());
    std::vector<std::wstring> kept;
    bool alreadyPresent = false;

    size_t start = 0;
    while (start <= currentPath.size()) {
        const size_t sep = currentPath.find(L';', start);
        const std::wstring_view piece = (sep == std::wstring::npos)
                ? std::wstring_view(currentPath).substr(start)
                : std::wstring_view(currentPath).substr(start, sep - start);
        if (!piece.empty()) {
            if (normalizeDirForPathCompare(piece) == targetNorm) {
                alreadyPresent = true;
            }
            kept.emplace_back(piece);
        }
        if (sep == std::wstring::npos) break;
        start = sep + 1;
    }

    if (alreadyPresent) {
        return true;
    }

    kept.push_back(binDir.wstring());
    std::wstring updated;
    for (size_t i = 0; i < kept.size(); i++) {
        if (i > 0) updated += L';';
        updated += kept[i];
    }

    if (!regSetString(HKEY_CURRENT_USER, L"Environment", L"Path", updated, REG_EXPAND_SZ)) {
        return false;
    }
    addedNew = true;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
            reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000, nullptr);
    return true;
}

bool removeFromUserPath(const std::filesystem::path& binDir, bool& removedAny) {
    removedAny = false;
    std::wstring currentPath;
    if (!regReadString(HKEY_CURRENT_USER, L"Environment", L"Path", currentPath)) {
        return true;
    }

    const std::wstring targetNorm = normalizeDirForPathCompare(binDir.wstring());
    std::vector<std::wstring> kept;

    size_t start = 0;
    while (start <= currentPath.size()) {
        const size_t sep = currentPath.find(L';', start);
        const std::wstring_view piece = (sep == std::wstring::npos)
                ? std::wstring_view(currentPath).substr(start)
                : std::wstring_view(currentPath).substr(start, sep - start);
        if (!piece.empty()) {
            if (normalizeDirForPathCompare(piece) == targetNorm) {
                removedAny = true;
            } else {
                kept.emplace_back(piece);
            }
        }
        if (sep == std::wstring::npos) break;
        start = sep + 1;
    }

    if (!removedAny) {
        return true;
    }

    std::wstring updated;
    for (size_t i = 0; i < kept.size(); i++) {
        if (i > 0) updated += L';';
        updated += kept[i];
    }

    if (!regSetString(HKEY_CURRENT_USER, L"Environment", L"Path", updated, REG_EXPAND_SZ)) {
        return false;
    }
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
            reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000, nullptr);
    return true;
}

void refreshShellIconCache() {
    wchar_t sysDir[MAX_PATH] = {};
    const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring cmd = (len > 0 && len < MAX_PATH)
            ? (L"\"" + std::wstring(sysDir, len) + L"\\ie4uinit.exe\" -show")
            : L"ie4uinit.exe -show";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 3000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

struct FormatAssocSpec {
    const wchar_t* progId;
    const wchar_t* friendlyName;
    int iconResId;
};

FormatAssocSpec formatSpecForExtension(const std::string_view extUtf8) {
    if (extUtf8 == ".png") return {L"epsydo.Image.PNG", L"PNG Image", 201};
    if (extUtf8 == ".jpg" || extUtf8 == ".jpeg" || extUtf8 == ".jfif") {
        return {L"epsydo.Image.JPG", L"JPEG Image", 202};
    }
    if (extUtf8 == ".webp") return {L"epsydo.Image.WEBP", L"WebP Image", 203};
    if (extUtf8 == ".gif") return {L"epsydo.Image.GIF", L"GIF Image", 204};
    if (extUtf8 == ".bmp") return {L"epsydo.Image.BMP", L"Bitmap Image", 205};
    if (extUtf8 == ".psd") return {L"epsydo.Image.PSD", L"Photoshop Image", 206};
    if (extUtf8 == ".tga") return {L"epsydo.Image.TGA", L"TGA Image", 207};
    if (extUtf8 == ".hdr") return {L"epsydo.Image.HDR", L"HDR Image", 208};
    if (extUtf8 == ".pic") return {L"epsydo.Image.PIC", L"PIC Image", 209};
    if (extUtf8 == ".pnm" || extUtf8 == ".pgm" || extUtf8 == ".ppm") {
        return {L"epsydo.Image.PNM", L"PNM Image", 210};
    }
    return {PROG_ID, L"epsydo Image", 201};
}

bool registerImageAssociations(const std::filesystem::path& installedExe) {
    const std::wstring exeStr = installedExe.wstring();
    const std::wstring openCmd = L"\"" + exeStr + L"\" \"%1\"";
    // App icon (-102) for epsydo itself and Explorer context menu verbs.
    const std::wstring appIconVal = exeStr + L",-102";

    bool ok = true;

    const auto registerProgId = [&](const wchar_t* progId, const wchar_t* friendlyName, const int iconResId) {
        const std::wstring progKey = std::wstring(L"Software\\Classes\\") + progId;
        const std::wstring typeIconVal = exeStr + L",-" + std::to_wstring(iconResId);
        ok &= regSetString(HKEY_CURRENT_USER, progKey, nullptr, friendlyName);
        ok &= regSetString(HKEY_CURRENT_USER, progKey, L"FriendlyTypeName", friendlyName);
        ok &= regSetString(HKEY_CURRENT_USER, progKey + L"\\DefaultIcon", nullptr, typeIconVal);
        ok &= regSetString(HKEY_CURRENT_USER, progKey + L"\\shell", nullptr, L"open");
        ok &= regSetString(HKEY_CURRENT_USER, progKey + L"\\shell\\open", nullptr, L"Open with epsydo");
        ok &= regSetString(HKEY_CURRENT_USER, progKey + L"\\shell\\open\\command", nullptr, openCmd);
    };

    // 1. Legacy generic ProgID (kept for backwards compatibility with existing UserChoice entries)
    //    plus dedicated per-format ProgIDs so each image type displays its own color-coded file icon.
    registerProgId(PROG_ID, L"epsydo Image", 201);
    for (const std::string_view extUtf8 : file_utils::supportedImageExtensions()) {
        const FormatAssocSpec spec = formatSpecForExtension(extUtf8);
        registerProgId(spec.progId, spec.friendlyName, spec.iconResId);
    }

    // 2. Application entry: HKCU\Software\Classes\Applications\epsydo.exe
    const std::wstring appKey = L"Software\\Classes\\Applications\\epsydo.exe";
    ok &= regSetString(HKEY_CURRENT_USER, appKey, L"FriendlyAppName", L"epsydo");
    ok &= regSetString(HKEY_CURRENT_USER, appKey + L"\\DefaultIcon", nullptr, appIconVal);
    ok &= regSetString(HKEY_CURRENT_USER, appKey + L"\\shell\\open", nullptr, L"Open with epsydo");
    ok &= regSetString(HKEY_CURRENT_USER, appKey + L"\\shell\\open\\command", nullptr, openCmd);

    // 3. Capabilities & RegisteredApplications (Windows 10/11 Default Apps integration)
    ok &= regSetString(HKEY_CURRENT_USER, CAPABILITIES_SUBKEY, L"ApplicationName", L"epsydo");
    ok &= regSetString(HKEY_CURRENT_USER, CAPABILITIES_SUBKEY, L"ApplicationDescription",
            L"Minimal Vulkan image viewer");
    ok &= regSetString(HKEY_CURRENT_USER, CAPABILITIES_SUBKEY, L"ApplicationIcon", appIconVal);
    ok &= regSetString(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", APP_KEY_NAME, CAPABILITIES_SUBKEY);

    const std::wstring fileAssocKey = std::wstring(CAPABILITIES_SUBKEY) + L"\\FileAssociations";
    const std::wstring supportedTypesKey = appKey + L"\\SupportedTypes";

    // 4. Per-extension ProgID defaults, OpenWithProgids, SupportedTypes, and Capabilities\FileAssociations.
    for (const std::string_view extUtf8 : file_utils::supportedImageExtensions()) {
        const FormatAssocSpec spec = formatSpecForExtension(extUtf8);
        const std::wstring extStr = asciiToWide(extUtf8);
        const std::wstring extKey = L"Software\\Classes\\" + extStr;
        ok &= regSetString(HKEY_CURRENT_USER, extKey, nullptr, spec.progId);
        ok &= regSetEmptyNone(HKEY_CURRENT_USER, extKey + L"\\OpenWithProgids", spec.progId);
        regDeleteValueQuiet(HKEY_CURRENT_USER, extKey + L"\\OpenWithProgids", PROG_ID);
        ok &= regSetString(HKEY_CURRENT_USER, supportedTypesKey, extStr.c_str(), L"");
        ok &= regSetString(HKEY_CURRENT_USER, fileAssocKey, extStr.c_str(), spec.progId);
    }

    // 5. Explorer right-click verb for all image file types ("Open with epsydo").
    const std::wstring sysImgVerb = L"Software\\Classes\\SystemFileAssociations\\image\\shell\\open_with_epsydo";
    ok &= regSetString(HKEY_CURRENT_USER, sysImgVerb, nullptr, L"Open with epsydo");
    ok &= regSetString(HKEY_CURRENT_USER, sysImgVerb, L"Icon", appIconVal);
    ok &= regSetString(HKEY_CURRENT_USER, sysImgVerb + L"\\command", nullptr, openCmd);

    // 6. Explorer right-click verb for folders, folder backgrounds, and drives ("Open Folder with epsydo").
    const std::wstring dirBgCmd = L"\"" + exeStr + L"\" \"%V\"";
    const auto registerFolderVerb = [&](const std::wstring& key, const std::wstring& cmd) {
        ok &= regSetString(HKEY_CURRENT_USER, key, nullptr, L"Open Folder with epsydo");
        ok &= regSetString(HKEY_CURRENT_USER, key, L"Icon", appIconVal);
        ok &= regSetString(HKEY_CURRENT_USER, key + L"\\command", nullptr, cmd);
    };
    registerFolderVerb(L"Software\\Classes\\Directory\\shell\\open_with_epsydo", openCmd);
    registerFolderVerb(L"Software\\Classes\\Directory\\Background\\shell\\open_with_epsydo", dirBgCmd);
    registerFolderVerb(L"Software\\Classes\\Drive\\shell\\open_with_epsydo", openCmd);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    refreshShellIconCache();
    return ok;
}

void unregisterImageAssociations() {
    regDeleteTreeQuiet(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + PROG_ID);
    for (const std::string_view extUtf8 : file_utils::supportedImageExtensions()) {
        const FormatAssocSpec spec = formatSpecForExtension(extUtf8);
        regDeleteTreeQuiet(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + spec.progId);
    }
    regDeleteTreeQuiet(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\epsydo.exe");
    regDeleteTreeQuiet(HKEY_CURRENT_USER, L"Software\\epsydo");
    regDeleteValueQuiet(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", APP_KEY_NAME);
    regDeleteTreeQuiet(HKEY_CURRENT_USER,
            L"Software\\Classes\\SystemFileAssociations\\image\\shell\\open_with_epsydo");
    regDeleteTreeQuiet(HKEY_CURRENT_USER,
            L"Software\\Classes\\Directory\\shell\\open_with_epsydo");
    regDeleteTreeQuiet(HKEY_CURRENT_USER,
            L"Software\\Classes\\Directory\\Background\\shell\\open_with_epsydo");
    regDeleteTreeQuiet(HKEY_CURRENT_USER,
            L"Software\\Classes\\Drive\\shell\\open_with_epsydo");

    for (const std::string_view extUtf8 : file_utils::supportedImageExtensions()) {
        const FormatAssocSpec spec = formatSpecForExtension(extUtf8);
        const std::wstring extStr = asciiToWide(extUtf8);
        const std::wstring extKey = L"Software\\Classes\\" + extStr;
        regDeleteValueQuiet(HKEY_CURRENT_USER, extKey + L"\\OpenWithProgids", PROG_ID);
        regDeleteValueQuiet(HKEY_CURRENT_USER, extKey + L"\\OpenWithProgids", spec.progId);
        std::wstring currentDefault;
        if (regReadString(HKEY_CURRENT_USER, extKey, nullptr, currentDefault)) {
            const std::wstring curLow = toLowerWide(currentDefault);
            if (curLow == toLowerWide(PROG_ID) || curLow == toLowerWide(spec.progId)) {
                regDeleteValueQuiet(HKEY_CURRENT_USER, extKey, nullptr);
            }
        }
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    refreshShellIconCache();
}

bool isDefaultForCommonImages() {
    static constexpr std::array<std::string_view, 3> COMMON = {".png", ".jpg", ".jpeg"};
    const std::wstring legacyExpected = toLowerWide(PROG_ID);
    for (const std::string_view extUtf8 : COMMON) {
        const std::wstring ext = asciiToWide(extUtf8);
        const std::wstring formatExpected = toLowerWide(formatSpecForExtension(extUtf8).progId);
        const std::wstring base = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\")
                + ext;
        std::wstring progId;
        // Windows 11 24H2+ stores the active default under UserChoiceLatest\ProgId,
        // leaving the legacy UserChoice key stale; check UserChoiceLatest first.
        bool found = regReadString(HKEY_CURRENT_USER, base + L"\\UserChoiceLatest\\ProgId", L"ProgId", progId);
        if (!found || progId.empty()) {
            found = regReadString(HKEY_CURRENT_USER, base + L"\\UserChoice", L"ProgId", progId);
        }
        const std::wstring actual = toLowerWide(progId);
        if (!found || (actual != formatExpected && actual != legacyExpected)) {
            return false;
        }
    }
    return true;
}

bool scheduleDeferredFolderRemoval(const std::filesystem::path& folder) {
    // Resolve cmd.exe and ping.exe from System32 rather than relying on PATH.
    std::wstring sysDir(MAX_PATH, L'\0');
    UINT sysLen = GetSystemDirectoryW(sysDir.data(), static_cast<UINT>(sysDir.size()));
    if (sysLen >= sysDir.size()) {
        sysDir.resize(sysLen + 1);
        sysLen = GetSystemDirectoryW(sysDir.data(), static_cast<UINT>(sysDir.size()));
    }
    if (sysLen == 0 || sysLen >= sysDir.size()) {
        return false;
    }
    sysDir.resize(sysLen);
    while (!sysDir.empty() && sysDir.back() == L'\\') {
        sysDir.pop_back();
    }

    const std::wstring cmdExe = sysDir + L"\\cmd.exe";
    const std::wstring pingExe = sysDir + L"\\ping.exe";

    // Runs from %TEMP% so the helper process does not hold an open handle on folder.
    std::error_code ec;
    const std::filesystem::path tempDir = std::filesystem::temp_directory_path(ec);
    const std::wstring workDir = (!ec && !tempDir.empty()) ? tempDir.wstring() : L"C:\\";

    // Pass the target folder via an environment variable with delayed expansion (/v:on)
    // so special path characters (&, %, !, parentheses, spaces) cannot break cmd parsing
    // or collide with the %i loop variable.
    if (!SetEnvironmentVariableW(L"EPSYDO_RM_DIR", folder.wstring().c_str())) {
        return false;
    }

    std::wstring cmd =
            L"\"" + cmdExe + L"\" /d /v:on /s /c \""
            L"for /L %i in (1,1,60) do (\"" + pingExe + L"\" -n 2 127.0.0.1 >nul 2>nul & "
            L"rmdir /s /q \"!EPSYDO_RM_DIR!\" >nul 2>nul & "
            L"if not exist \"!EPSYDO_RM_DIR!\" (exit 0))\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(
            cmdExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &pi);
    SetEnvironmentVariableW(L"EPSYDO_RM_DIR", nullptr);
    if (!ok) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

}  // namespace

InstallResult runInstall() {
    InstallResult result;
    std::ostringstream out;

    const std::filesystem::path home = platform::userHomeDir();
    if (home.empty()) {
        result.summary = "Could not determine user home directory (USERPROFILE).";
        return result;
    }

    const std::filesystem::path srcExe = currentExecutablePath();
    if (srcExe.empty()) {
        result.summary = "Could not determine current executable path.";
        return result;
    }

    const std::filesystem::path binDir = home / L".epsydo" / L"bin";
    const std::filesystem::path dstExe = binDir / L"epsydo.exe";

    std::error_code ec;
    std::filesystem::create_directories(binDir, ec);
    if (ec) {
        result.summary = "Could not create install directory " + utf8FromPath(binDir) + ": " + ec.message();
        return result;
    }

    const std::wstring srcNorm = toLowerWide(resolveFullPath(srcExe).wstring());
    const std::wstring dstNorm = toLowerWide(resolveFullPath(dstExe).wstring());
    if (srcNorm != dstNorm) {
        if (!CopyFileW(srcExe.c_str(), dstExe.c_str(), FALSE)) {
            const DWORD err = GetLastError();
            result.summary = "Could not copy epsydo.exe to " + utf8FromPath(dstExe)
                    + " (Win32 error " + std::to_string(err)
                    + "; close any running epsydo instance and retry).";
            return result;
        }
        out << "Installed executable: " << utf8FromPath(dstExe) << "\n";
        const std::filesystem::path srcPdb = srcExe.parent_path() / L"epsydo.pdb";
        const std::filesystem::path dstPdb = binDir / L"epsydo.pdb";
        std::error_code pdbEc;
        if (std::filesystem::exists(srcPdb, pdbEc) && !pdbEc) {
            if (CopyFileW(srcPdb.c_str(), dstPdb.c_str(), FALSE)) {
                out << "Installed debug symbols: " << utf8FromPath(dstPdb) << "\n";
            }
        }
    } else {
        out << "Executable already at: " << utf8FromPath(dstExe) << "\n";
    }

    bool addedToPath = false;
    if (!ensureInUserPath(binDir, addedToPath)) {
        result.summary = "Installed exe, but could not read or update your user PATH, so it was left unchanged.";
        return result;
    }
    out << (addedToPath ? "Added to user PATH: " : "Already in user PATH: ") << utf8FromPath(binDir) << "\n";

    if (!registerImageAssociations(dstExe)) {
        result.summary = "Installed exe and PATH, but failed to write one or more registry association keys.";
        return result;
    }
    out << "Registered image file associations and Explorer context menu for epsydo.\n";

    if (!isDefaultForCommonImages()) {
        // Windows 10/11 protects existing UserChoice entries with a per-user hash; open Settings directly on
        // epsydo's registered default-apps page so you can confirm it as default in one click.
        ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps?registeredAppUser=epsydo",
                nullptr, nullptr, SW_SHOWNORMAL);
        out << "Opened Windows Default Apps for epsydo (Windows requires clicking 'Set default' to replace an existing default viewer).\n";
    } else {
        out << "epsydo is already set as the default image viewer.\n";
    }

    result.success = true;
    result.summary = out.str();
    return result;
}

InstallResult runUninstall() {
    InstallResult result;
    std::ostringstream out;

    const std::filesystem::path home = platform::userHomeDir();
    if (home.empty()) {
        result.summary = "Could not determine user home directory (USERPROFILE).";
        return result;
    }

    const std::filesystem::path epsydoRoot = home / L".epsydo";
    const std::filesystem::path binDir = epsydoRoot / L"bin";

    bool removedFromPath = false;
    if (!removeFromUserPath(binDir, removedFromPath)) {
        result.summary = "Failed to update user PATH in HKCU\\Environment.";
        return result;
    }
    out << (removedFromPath ? "Removed from user PATH: " : "Not present in user PATH: ")
        << utf8FromPath(binDir) << "\n";

    unregisterImageAssociations();
    out << "Removed epsydo Windows registry associations and Explorer context menu entries.\n";

    std::error_code ec;
    if (std::filesystem::exists(epsydoRoot, ec)) {
        const std::filesystem::path selfExe = currentExecutablePath();
        const bool runningFromInstalledDir = !selfExe.empty() && isPathInsideDir(selfExe, epsydoRoot);

        if (runningFromInstalledDir) {
            // Remove everything except the running exe right away (thumbs/data), then delete the remaining folder on exit.
            for (const auto& entry : std::filesystem::directory_iterator(epsydoRoot, ec)) {
                if (isPathInsideDir(selfExe, entry.path())) continue;
                std::error_code rmEc;
                std::filesystem::remove_all(entry.path(), rmEc);
            }
            if (!scheduleDeferredFolderRemoval(epsydoRoot)) {
                result.summary = out.str() + "Could not schedule removal of " + utf8FromPath(epsydoRoot) + ".";
                return result;
            }
            out << "Scheduled removal of " << utf8FromPath(epsydoRoot) << " upon exit.\n";
        } else {
            std::filesystem::remove_all(epsydoRoot, ec);
            if (ec) {
                result.summary = out.str() + "Could not remove " + utf8FromPath(epsydoRoot)
                        + " (" + ec.message() + "; close any running epsydo instance and retry).";
                return result;
            }
            out << "Removed folder and data: " << utf8FromPath(epsydoRoot) << "\n";
        }
    } else {
        out << "Folder already absent: " << utf8FromPath(epsydoRoot) << "\n";
    }

    result.success = true;
    result.summary = out.str();
    return result;
}

#else

InstallResult runInstall() {
    InstallResult result;
    result.summary = "install is currently implemented for Windows.";
    return result;
}

InstallResult runUninstall() {
    InstallResult result;
    result.summary = "uninstall is currently implemented for Windows.";
    return result;
}

#endif
