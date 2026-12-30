#include "../platform.h"
#include "win32_internal.h"
#include "win32_raii.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace platform {

namespace {

using Microsoft::WRL::ComPtr;
using win32_internal::ScopedComSta;
using win32_internal::UniqueBitmap;
using win32_internal::UniqueCoTaskMem;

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
        const std::string fsStr = shellItemDisplayName(item.Get(), SIGDN_FILESYSPATH);
        if (!fsStr.empty()) {
            node.fsPath = std::filesystem::path(win32_internal::utf8ToWide(fsStr));
            node.iconKey = "fs:" + fsStr;
        } else {
            const std::string parseStr = shellItemDisplayName(item.Get(), SIGDN_DESKTOPABSOLUTEPARSING);
            node.iconKey = !parseStr.empty() ? ("shell:" + parseStr) : ("pidl:" + std::to_string(node.id));
        }

        SFGAOF attrs = 0;
        if (SUCCEEDED(item->GetAttributes(
                SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_FILESYSTEM | SFGAO_STREAM, &attrs))) {
            node.hasChildren = ((attrs & SFGAO_HASSUBFOLDER) != 0) && ((attrs & SFGAO_STREAM) == 0);
            if (isHomeRoot) node.hasChildren = true;
            node.isVirtualLink = node.fsPath.empty();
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

}  // namespace platform
