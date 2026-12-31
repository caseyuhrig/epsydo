#include "core/logging.hpp"
#include "platform/platform.hpp"
#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"

#include <windows.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace platform {

namespace {

using Microsoft::WRL::ComPtr;
using win32_internal::ScopedComSta;
using win32_internal::UniqueBitmap;
using win32_internal::UniqueCoTaskMem;
using win32_internal::UniqueMenu;

bool looksLikeFilesystemPath(const std::string& s) {
    if (s.size() >= 3 &&
        std::isalpha(static_cast<unsigned char>(s[0])) != 0 &&
        s[1] == ':' &&
        (s[2] == '\\' || s[2] == '/')) {
        return true;
    }
    return s.size() >= 2 && s[0] == '\\' && s[1] == '\\';
}

std::string asciiLower(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
    }
    return s;
}

std::string formatHresult(const HRESULT hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0')
        << static_cast<uint32_t>(hr);
    return oss.str();
}

std::wstring normalizePathForCompare(const std::filesystem::path& p) {
    std::wstring w = p.lexically_normal().wstring();
    while (w.size() > 3 && (w.back() == L'\\' || w.back() == L'/')) {
        w.pop_back();
    }
    return w;
}

bool pathsMatchCaseInsensitive(const std::filesystem::path& a, const std::filesystem::path& b) {
    const std::wstring wa = normalizePathForCompare(a);
    const std::wstring wb = normalizePathForCompare(b);
    return !wa.empty() && _wcsicmp(wa.c_str(), wb.c_str()) == 0;
}

std::vector<uint8_t> serializePidl(PCIDLIST_ABSOLUTE pidl) {
    if (pidl == nullptr) return {};
    const UINT bytes = ILGetSize(pidl);
    if (bytes == 0) return {};
    std::vector<uint8_t> out(bytes);
    std::memcpy(out.data(), pidl, bytes);
    return out;
}

UniqueCoTaskMem<PIDLIST_ABSOLUTE> deserializePidl(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 2) return {};
    auto* pidl = static_cast<PIDLIST_ABSOLUTE>(CoTaskMemAlloc(bytes.size()));
    if (pidl == nullptr) return {};
    std::memcpy(pidl, bytes.data(), bytes.size());
    return UniqueCoTaskMem<PIDLIST_ABSOLUTE>(pidl);
}

std::string shellDisplayName(IShellFolder* folder, PCUITEMID_CHILD child, const SHGDNF flags) {
    if (folder == nullptr) return {};
    STRRET strret{};
    if (FAILED(folder->GetDisplayNameOf(child, flags, &strret))) return {};
    UniqueCoTaskMem<PWSTR> outStr;
    if (FAILED(StrRetToStrW(&strret, child, outStr.put())) || !outStr) return {};
    return win32_internal::wideToUtf8(std::wstring(outStr.get()));
}

std::string shellItemDisplayName(IShellItem* item, const SIGDN sigdn) {
    if (item == nullptr) return {};
    UniqueCoTaskMem<PWSTR> outStr;
    if (FAILED(item->GetDisplayName(sigdn, outStr.put())) || !outStr) return {};
    return win32_internal::wideToUtf8(std::wstring(outStr.get()));
}

std::atomic<uint64_t> gNextNavNodeId{1};

NavNode makeNavNodeFromPidl(
        PCIDLIST_ABSOLUTE absPidl,
        const bool markPinned = false,
        const bool isHomeRoot = false) {
    NavNode node;
    node.id = gNextNavNodeId.fetch_add(1, std::memory_order_relaxed);
    node.isPinned = markPinned;
    node.isHomeRoot = isHomeRoot;
    if (absPidl == nullptr) return node;

    node.opaqueId = serializePidl(absPidl);

    ComPtr<IShellItem> item;
    if (SUCCEEDED(SHCreateItemFromIDList(absPidl, IID_PPV_ARGS(&item))) && item) {
        node.label = shellItemDisplayName(item.Get(), SIGDN_NORMALDISPLAY);
        std::string fsStr = shellItemDisplayName(item.Get(), SIGDN_FILESYSPATH);
        std::string parseStr;
        if (fsStr.empty()) {
            parseStr = shellItemDisplayName(item.Get(), SIGDN_DESKTOPABSOLUTEPARSING);
            if (looksLikeFilesystemPath(parseStr)) {
                fsStr = parseStr;
            }
        }
        if (fsStr.empty() && markPinned) {
            ComPtr<IShellItem2> item2;
            if (SUCCEEDED(item.As(&item2)) && item2) {
                auto tryPropertyPath = [&](const PROPERTYKEY& key) -> std::string {
                    UniqueCoTaskMem<PWSTR> val;
                    if (SUCCEEDED(item2->GetString(key, val.put())) && val) {
                        std::string utf8 = win32_internal::wideToUtf8(std::wstring(val.get()));
                        if (looksLikeFilesystemPath(utf8)) return utf8;
                    }
                    return {};
                };
                fsStr = tryPropertyPath(PKEY_Link_TargetParsingPath);
                if (fsStr.empty()) fsStr = tryPropertyPath(PKEY_ItemPathDisplay);
            }
        }
        if (fsStr.empty() && markPinned) {
            wchar_t pathBuf[MAX_PATH * 4]{};
            if (SHGetPathFromIDListEx(absPidl, pathBuf, ARRAYSIZE(pathBuf), GPFIDL_DEFAULT) && pathBuf[0] != L'\0') {
                std::string utf8 = win32_internal::wideToUtf8(std::wstring(pathBuf));
                if (looksLikeFilesystemPath(utf8)) fsStr = std::move(utf8);
            }
        }

        if (!fsStr.empty()) {
            node.fsPath = std::filesystem::path(win32_internal::utf8ToWide(fsStr));
            node.iconKey = "fs:" + fsStr;
        } else {
            if (parseStr.empty()) {
                parseStr = shellItemDisplayName(item.Get(), SIGDN_DESKTOPABSOLUTEPARSING);
            }
            node.iconKey = !parseStr.empty() ? ("shell:" + parseStr) : ("pidl:" + std::to_string(node.id));
        }

        node.isVirtualLink = node.fsPath.empty();
        SFGAOF attrs = 0;
        if (SUCCEEDED(item->GetAttributes(
                SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_FILESYSTEM | SFGAO_STREAM, &attrs))) {
            node.hasChildren = ((attrs & SFGAO_HASSUBFOLDER) != 0) && ((attrs & SFGAO_STREAM) == 0);
            if (isHomeRoot) node.hasChildren = true;
        }
    }
    return node;
}

}  // namespace

RgbaBitmap extractNavNodeIconRgba(const NavNode& node, const int iconPx) {
    try {
        ScopedComSta com;
        RgbaBitmap result;
        if (iconPx <= 0) return result;

        ComPtr<IShellItemImageFactory> factory;
        if (!node.opaqueId.empty()) {
            if (auto pidl = deserializePidl(node.opaqueId)) {
                SHCreateItemFromIDList(pidl.get(), IID_PPV_ARGS(&factory));
            }
        }
        if (!factory && !node.fsPath.empty()) {
            SHCreateItemFromParsingName(node.fsPath.c_str(), nullptr, IID_PPV_ARGS(&factory));
        }
        if (!factory) return result;

        SIZE sz{iconPx, iconPx};
        const SIIGBF flags = (iconPx <= 24)
                ? SIIGBF_ICONONLY
                : (SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK);
        UniqueBitmap hbm;
        if (SUCCEEDED(factory->GetImage(sz, flags, hbm.put())) && hbm) {
            result = win32_internal::hbitmapToRgba(hbm.get());
        }
        return result;
    } catch (...) {
        return {};
    }
}

std::vector<NavNode> loadRootNavNodes() {
    ScopedComSta com;
    std::vector<NavNode> roots;

    // 1. Home / Quick Access (Win11 CLSID_HomeFolder / Quick Access).
    {
        UniqueCoTaskMem<PIDLIST_ABSOLUTE> qaPidl;
        if (FAILED(SHParseDisplayName(L"shell:::{f874310e-b6b7-47dc-bc84-b9e6b38f5903}", nullptr, qaPidl.put(), 0, nullptr)) ||
            !qaPidl) {
            SHParseDisplayName(L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}", nullptr, qaPidl.put(), 0, nullptr);
        }
        if (qaPidl) {
            NavNode homeNode = makeNavNodeFromPidl(qaPidl.get(), false, /*isHomeRoot=*/true);
            if (homeNode.label.empty()) homeNode.label = "Home";
            homeNode.hasChildren = true;
            roots.push_back(std::move(homeNode));
        }
    }

    // 2. Gallery (Windows 11, if available).
    {
        UniqueCoTaskMem<PIDLIST_ABSOLUTE> galPidl;
        if (SUCCEEDED(SHParseDisplayName(L"shell:::{e88865ea-0e1c-4e20-9aa6-edcd0212c87c}", nullptr, galPidl.put(), 0, nullptr)) &&
            galPidl) {
            NavNode galNode = makeNavNodeFromPidl(galPidl.get(), false, false);
            if (!galNode.label.empty()) {
                galNode.hasChildren = false;
                roots.push_back(std::move(galNode));
            }
        }
    }

    // 3. Desktop root folder (actual filesystem Desktop).
    {
        UniqueCoTaskMem<PIDLIST_ABSOLUTE> deskPidl;
        if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_Desktop, 0, nullptr, deskPidl.put())) && deskPidl) {
            NavNode deskNode = makeNavNodeFromPidl(deskPidl.get(), false, false);
            if (!deskNode.label.empty()) {
                roots.push_back(std::move(deskNode));
            }
        }
    }

    // 4. Live Windows Desktop Shell Namespace (User Profile, OneDrive/Dropbox/Google Drive,
    //    This PC, Libraries, Network, Control Panel, Linux/WSL, etc.).
    ComPtr<IShellFolder> desktopFolder;
    if (SUCCEEDED(SHGetDesktopFolder(&desktopFolder)) && desktopFolder) {
        ComPtr<IEnumIDList> enumerator;
        if (SUCCEEDED(desktopFolder->EnumObjects(nullptr, SHCONTF_FOLDERS, &enumerator)) && enumerator) {
            UniqueCoTaskMem<PITEMID_CHILD> child;
            ULONG fetched = 0;
            while (enumerator->Next(1, child.put(), &fetched) == S_OK && fetched == 1 && child) {
                PCUITEMID_CHILD childPtr = child.get();
                SFGAOF attrs = SFGAO_FOLDER | SFGAO_STREAM | SFGAO_HIDDEN;
                desktopFolder->GetAttributesOf(1, &childPtr, &attrs);
                if ((attrs & SFGAO_FOLDER) != 0 && (attrs & SFGAO_STREAM) == 0 && (attrs & SFGAO_HIDDEN) == 0) {
                    std::string parseUpper = shellDisplayName(desktopFolder.Get(), childPtr, SHGDN_FORPARSING);
                    for (char& ch : parseUpper) {
                        if (ch >= 'a' && ch <= 'z') {
                            ch = static_cast<char>(ch - ('a' - 'A'));
                        }
                    }
                    // Skip Recycle Bin & duplicate Home/Gallery CLSIDs if already added above.
                    const bool isHomeOrGalleryOrBin =
                            parseUpper.find("{F874310E-B6B7-47DC-BC84-B9E6B38F5903}") != std::string::npos ||
                            parseUpper.find("{679F85CB-0220-4080-B29B-5540CC05AAB6}") != std::string::npos ||
                            parseUpper.find("{E88865EA-0E1C-4E20-9AA6-EDCD0212C87C}") != std::string::npos ||
                            parseUpper.find("{645FF040-5081-101B-9F08-00AA002F954E}") != std::string::npos;
                    if (!isHomeOrGalleryOrBin) {
                        NavNode n = makeNavNodeFromPidl(reinterpret_cast<PCIDLIST_ABSOLUTE>(childPtr), false, false);
                        if (!n.label.empty()) {
                            // Ensure This PC, Linux, Libraries, Network always show expand chevrons.
                            if (parseUpper.find("{20D04FE0-3AEA-1069-A2D8-08002B30309D}") != std::string::npos ||
                                parseUpper.find("{B2B4A4D1-2754-4140-A2EB-9A76D9D7CDC6}") != std::string::npos ||
                                parseUpper.find("{031E4825-7B94-4DC3-B131-E946B44C8DD5}") != std::string::npos ||
                                parseUpper.find("{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}") != std::string::npos) {
                                n.hasChildren = true;
                            }
                            roots.push_back(std::move(n));
                        }
                    }
                }
            }
        }
    }

    return roots;
}

std::vector<NavNode> loadChildNavNodes(const NavNode& parent) {
    ScopedComSta com;
    std::vector<NavNode> children;

    UniqueCoTaskMem<PIDLIST_ABSOLUTE> parentPidl;
    if (!parent.opaqueId.empty()) {
        parentPidl = deserializePidl(parent.opaqueId);
    } else if (!parent.fsPath.empty()) {
        SHParseDisplayName(parent.fsPath.c_str(), nullptr, parentPidl.put(), 0, nullptr);
    }
    if (!parentPidl) return children;

    ComPtr<IShellFolder> desktopFolder;
    ComPtr<IShellFolder> targetFolder;
    if (SUCCEEDED(SHGetDesktopFolder(&desktopFolder)) && desktopFolder) {
        if (ILIsEmpty(parentPidl.get())) {
            targetFolder = desktopFolder;
        } else {
            desktopFolder->BindToObject(parentPidl.get(), nullptr, IID_PPV_ARGS(&targetFolder));
        }
    }

    if (targetFolder) {
        ComPtr<IEnumIDList> enumerator;
        if (SUCCEEDED(targetFolder->EnumObjects(nullptr, SHCONTF_FOLDERS, &enumerator)) && enumerator) {
            UniqueCoTaskMem<PITEMID_CHILD> child;
            ULONG fetched = 0;
            while (enumerator->Next(1, child.put(), &fetched) == S_OK && fetched == 1 && child) {
                PCUITEMID_CHILD childPtr = child.get();
                SFGAOF attrs = SFGAO_FOLDER | SFGAO_STREAM | SFGAO_HIDDEN;
                targetFolder->GetAttributesOf(1, &childPtr, &attrs);
                if ((attrs & SFGAO_FOLDER) != 0 && (attrs & SFGAO_STREAM) == 0 && (attrs & SFGAO_HIDDEN) == 0) {
                    UniqueCoTaskMem<PIDLIST_ABSOLUTE> fullChild(ILCombine(parentPidl.get(), childPtr));
                    if (fullChild) {
                        NavNode n = makeNavNodeFromPidl(fullChild.get(), parent.isHomeRoot, false);
                        if (!n.label.empty()) {
                            children.push_back(std::move(n));
                        }
                    }
                }
            }
        }
    }

    return children;
}

bool activateVirtualNavNode(const NavNode& node) {
    ScopedComSta com;
    if (!node.opaqueId.empty()) {
        if (auto pidl = deserializePidl(node.opaqueId)) {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_IDLIST;
            sei.lpVerb = L"open";
            sei.lpIDList = pidl.get();
            sei.nShow = SW_SHOWNORMAL;
            return ShellExecuteExW(&sei) != FALSE;
        }
    }
    if (!node.fsPath.empty()) {
        return openFileWithDefaultApp(node.fsPath);
    }
    return false;
}

namespace {

bool navNodeMatches(const NavNode& candidate, const NavNode& target) {
    if (!target.opaqueId.empty() && candidate.opaqueId == target.opaqueId) {
        return true;
    }
    if (!target.fsPath.empty() && !candidate.fsPath.empty() &&
        pathsMatchCaseInsensitive(candidate.fsPath, target.fsPath)) {
        return true;
    }
    if (target.fsPath.empty() && !target.label.empty() && !candidate.label.empty()) {
        const std::wstring wa = win32_internal::utf8ToWide(candidate.label);
        const std::wstring wb = win32_internal::utf8ToWide(target.label);
        if (_wcsicmp(wa.c_str(), wb.c_str()) == 0) {
            return true;
        }
    }
    return false;
}

bool invokeContextMenuUnpin(IShellFolder* parentFolder, PCUITEMID_CHILD childPidl, std::string& diag) {
    if (parentFolder == nullptr || childPidl == nullptr) {
        diag = "null parentFolder or childPidl";
        return false;
    }

    ComPtr<IContextMenu> ctxMenu;
    HRESULT hr = parentFolder->GetUIObjectOf(
            nullptr, 1, &childPidl, IID_IContextMenu, nullptr,
            reinterpret_cast<void**>(ctxMenu.GetAddressOf()));
    if (FAILED(hr) || !ctxMenu) {
        diag = "GetUIObjectOf(IContextMenu) failed (" + formatHresult(hr) + ")";
        return false;
    }

    UniqueMenu menu(CreatePopupMenu());
    if (!menu) {
        diag = "CreatePopupMenu failed";
        return false;
    }

    constexpr UINT idFirst = 1;
    constexpr UINT idLast = 0x7FFF;
    hr = ctxMenu->QueryContextMenu(menu.get(), 0, idFirst, idLast, CMF_NORMAL);
    if (FAILED(hr)) {
        diag = "QueryContextMenu failed (" + formatHresult(hr) + ")";
        return false;
    }

    int bestPriority = 0;  // 2 = unpinfromhome, 1 = removefromhome
    UINT_PTR matchedOffset = 0;
    std::string matchedVerb;
    std::string seenVerbs;

    const int itemCount = GetMenuItemCount(menu.get());
    for (int i = 0; i < itemCount; ++i) {
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_ID | MIIM_FTYPE;
        if (!GetMenuItemInfoW(menu.get(), static_cast<UINT>(i), TRUE, &mii)) continue;
        if ((mii.fType & MFT_SEPARATOR) != 0 || mii.wID < idFirst || mii.wID > idLast) continue;

        const UINT_PTR offset = static_cast<UINT_PTR>(mii.wID - idFirst);
        std::string verb;
        wchar_t verbW[128]{};
        if (SUCCEEDED(ctxMenu->GetCommandString(
                offset, GCS_VERBW, nullptr, reinterpret_cast<char*>(verbW), ARRAYSIZE(verbW))) &&
            verbW[0] != L'\0') {
            verb = asciiLower(win32_internal::wideToUtf8(std::wstring(verbW)));
        } else {
            char verbA[128]{};
            if (SUCCEEDED(ctxMenu->GetCommandString(offset, GCS_VERBA, nullptr, verbA, ARRAYSIZE(verbA))) &&
                verbA[0] != '\0') {
                verb = asciiLower(std::string(verbA));
            }
        }
        if (verb.empty()) continue;

        if (!seenVerbs.empty()) seenVerbs += ", ";
        seenVerbs += verb;

        if (verb == "unpinfromhome" && bestPriority < 2) {
            bestPriority = 2;
            matchedOffset = offset;
            matchedVerb = verb;
        } else if (verb == "removefromhome" && bestPriority < 1) {
            bestPriority = 1;
            matchedOffset = offset;
            matchedVerb = verb;
        }
    }

    if (bestPriority > 0) {
        CMINVOKECOMMANDINFOEX ici{};
        ici.cbSize = sizeof(ici);
        ici.fMask = CMIC_MASK_FLAG_NO_UI;
        ici.lpVerb = MAKEINTRESOURCEA(matchedOffset);
        ici.nShow = SW_HIDE;
        hr = ctxMenu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici));
        if (SUCCEEDED(hr)) {
            diag = "invoked '" + matchedVerb + "'";
            return true;
        }
        diag = "InvokeCommand('" + matchedVerb + "') failed (" + formatHresult(hr) + ")";
    }

    // Fallback: invoke canonical verb directly even if it was omitted from GetCommandString.
    CMINVOKECOMMANDINFOEX iciDirect{};
    iciDirect.cbSize = sizeof(iciDirect);
    iciDirect.fMask = CMIC_MASK_UNICODE | CMIC_MASK_FLAG_NO_UI;
    iciDirect.lpVerb = "unpinfromhome";
    iciDirect.lpVerbW = L"unpinfromhome";
    iciDirect.nShow = SW_HIDE;
    hr = ctxMenu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&iciDirect));
    if (SUCCEEDED(hr)) {
        diag = "invoked direct 'unpinfromhome'";
        return true;
    }

    if (!diag.empty()) diag += "; ";
    diag += "direct InvokeCommand('unpinfromhome') failed (" + formatHresult(hr) + ")";
    if (!seenVerbs.empty()) {
        diag += "; verbs=[" + seenVerbs + "]";
    }
    return false;
}

bool visitShellContainerForNode(
        const wchar_t* containerParsingName,
        const NavNode& target,
        const bool invokeUnpin,
        bool& foundOut,
        std::string& diag) {
    foundOut = false;
    UniqueCoTaskMem<PIDLIST_ABSOLUTE> containerPidl;
    HRESULT hr = SHParseDisplayName(containerParsingName, nullptr, containerPidl.put(), 0, nullptr);
    if (FAILED(hr) || !containerPidl) {
        diag = "SHParseDisplayName failed (" + formatHresult(hr) + ")";
        return false;
    }

    ComPtr<IShellFolder> desktopFolder;
    ComPtr<IShellFolder> containerFolder;
    hr = SHGetDesktopFolder(&desktopFolder);
    if (FAILED(hr) || !desktopFolder) {
        diag = "SHGetDesktopFolder failed (" + formatHresult(hr) + ")";
        return false;
    }
    hr = desktopFolder->BindToObject(containerPidl.get(), nullptr, IID_PPV_ARGS(&containerFolder));
    if (FAILED(hr) || !containerFolder) {
        diag = "BindToObject(container) failed (" + formatHresult(hr) + ")";
        return false;
    }

    ComPtr<IEnumIDList> enumerator;
    hr = containerFolder->EnumObjects(nullptr, SHCONTF_FOLDERS, &enumerator);
    if (FAILED(hr) || !enumerator) {
        diag = "EnumObjects failed (" + formatHresult(hr) + ")";
        return false;
    }

    UniqueCoTaskMem<PITEMID_CHILD> child;
    ULONG fetched = 0;
    while (enumerator->Next(1, child.put(), &fetched) == S_OK && fetched == 1 && child) {
        PCUITEMID_CHILD childPtr = child.get();
        UniqueCoTaskMem<PIDLIST_ABSOLUTE> fullChild(ILCombine(containerPidl.get(), childPtr));
        if (!fullChild) continue;
        const NavNode candidate = makeNavNodeFromPidl(fullChild.get(), /*markPinned=*/true, /*isHomeRoot=*/false);
        if (!navNodeMatches(candidate, target)) continue;

        foundOut = true;
        if (!invokeUnpin) return true;
        return invokeContextMenuUnpin(containerFolder.Get(), childPtr, diag);
    }

    diag = "item not found in shell container";
    return false;
}

bool isStillInQuickAccess(const NavNode& node) {
    bool foundQa = false;
    std::string ignored;
    visitShellContainerForNode(
            L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}", node, /*invokeUnpin=*/false, foundQa, ignored);
    if (foundQa) return true;

    bool foundHome = false;
    visitShellContainerForNode(
            L"shell:::{f874310e-b6b7-47dc-bc84-b9e6b38f5903}", node, /*invokeUnpin=*/false, foundHome, ignored);
    return foundHome;
}

}  // namespace

bool unpinNavNode(const NavNode& node, std::string& errorOut) {
    errorOut.clear();
    ScopedComSta com;
    if (!com.ok()) {
        errorOut = "Could not initialize Windows Shell COM to unpin \"" + node.label + "\".";
        app_log::logError("unpinNavNode failed for \"" + node.label + "\": COM initialization failed");
        return false;
    }

    std::string diagPidl;
    if (!node.opaqueId.empty()) {
        if (auto absPidl = deserializePidl(node.opaqueId)) {
            ComPtr<IShellFolder> parentFolder;
            PCUITEMID_CHILD childPidl = nullptr;
            const HRESULT hr = SHBindToParent(absPidl.get(), IID_PPV_ARGS(&parentFolder), &childPidl);
            if (SUCCEEDED(hr) && parentFolder && childPidl != nullptr) {
                if (invokeContextMenuUnpin(parentFolder.Get(), childPidl, diagPidl) &&
                    !isStillInQuickAccess(node)) {
                    app_log::logInfo("Unpinned nav link \"" + node.label + "\" via PIDL (" + diagPidl + ")");
                    return true;
                }
            } else {
                diagPidl = "SHBindToParent failed (" + formatHresult(hr) + ")";
            }
        } else {
            diagPidl = "PIDL deserialization failed";
        }
    }

    bool foundQa = false;
    std::string diagQa;
    if (visitShellContainerForNode(
            L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}", node, /*invokeUnpin=*/true, foundQa, diagQa) &&
        !isStillInQuickAccess(node)) {
        app_log::logInfo("Unpinned nav link \"" + node.label + "\" via Quick Access container (" + diagQa + ")");
        return true;
    }

    bool foundHome = false;
    std::string diagHome;
    if (visitShellContainerForNode(
            L"shell:::{f874310e-b6b7-47dc-bc84-b9e6b38f5903}", node, /*invokeUnpin=*/true, foundHome, diagHome) &&
        !isStillInQuickAccess(node)) {
        app_log::logInfo("Unpinned nav link \"" + node.label + "\" via Home container (" + diagHome + ")");
        return true;
    }

    if (!foundQa && !foundHome) {
        app_log::logInfo("Pinned nav link \"" + node.label + "\" is already absent from Quick Access; removing from sidebar");
        return true;
    }

    app_log::logError("Failed to unpin nav link \"" + node.label + "\" (path=\"" +
            win32_internal::wideToUtf8(node.fsPath.wstring()) + "\"): pidl=[" + diagPidl +
            "] qa=[" + diagQa + "] home=[" + diagHome + "]");
    errorOut = "Windows could not unpin \"" + node.label +
            "\" from Quick Access. The pinned shortcut entry may be locked or corrupted in Windows Quick Access.";
    return false;
}

}  // namespace platform
