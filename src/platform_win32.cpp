#include "platform.h"
#include "image_io.h"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <commoncontrols.h>
#include <dbghelp.h>
#include <dwmapi.h>
#include <roapi.h>
#include <shellapi.h>
#include <shcore.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <mmsystem.h>
#include <timeapi.h>
#include <winstring.h>
#include <wrl/client.h>
#include <windows.foundation.h>
#include <windows.storage.streams.h>
#include <windows.data.pdf.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef FOFX_RECYCLEONDELETE
#define FOFX_RECYCLEONDELETE 0x00080000
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_DONOTROUND
#define DWMWCP_DONOTROUND 1
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef WM_DWMCOLORIZATIONCOLORCHANGED
#define WM_DWMCOLORIZATIONCOLORCHANGED 0x0320
#endif

namespace platform {

namespace {

constexpr int MIN_WINDOW_SIZE = 64;
constexpr int RESIZE_BORDER_PX = 8;
constexpr WORD IDI_APP_ICON = 101;
constexpr auto CURSOR_HIDE_DELAY = std::chrono::seconds(3);

constexpr wchar_t OWNER_WINDOW_CLASS[] = L"epsydo_owner_window";
constexpr wchar_t METADATA_WINDOW_CLASS[] = L"epsydo_metadata_window";
constexpr wchar_t MOVE_PROGRESS_WINDOW_CLASS[] = L"epsydo_move_progress_window";

constexpr int ID_MOVE_PROGRESS_LABEL = 2001;
constexpr int ID_MOVE_PROGRESS_BAR = 2002;
constexpr int ID_MOVE_PROGRESS_CANCEL = 2003;

constexpr UINT CMD_COPY_FILENAME = 1001;
constexpr UINT CMD_COPY_PATH = 1002;
constexpr UINT CMD_COPY_IMAGE = 1003;
constexpr UINT CMD_OPEN_FOLDER = 1004;
constexpr UINT CMD_THUMBNAILS = 1005;
constexpr UINT CMD_SORT_LAST_MODIFIED = 1006;
constexpr UINT CMD_SORT_NAME = 1007;
constexpr UINT CMD_TOGGLE_FAVORITE = 1008;
constexpr UINT CMD_MOVE_FAVORITES = 1009;
constexpr UINT CMD_IMAGE_INFO = 1010;
constexpr UINT CMD_DELETE = 1011;
constexpr UINT CMD_PREV_FAVORITE = 1012;
constexpr UINT CMD_NEXT_FAVORITE = 1013;
constexpr UINT CMD_SIZE_FIT80 = 1014;
constexpr UINT CMD_SIZE_FULLSCREEN = 1015;
constexpr UINT CMD_SIZE_ACTUAL = 1016;
constexpr UINT CMD_QUIT = 1017;
constexpr UINT CMD_BLACK_BACKGROUND = 1018;
constexpr UINT CMD_PARENT_FOLDER = 1019;
constexpr UINT CMD_CHECK_DUPLICATES = 1020;
constexpr UINT CMD_RENAME = 1021;
constexpr UINT CMD_FAVORITES_FILTER = 1022;
constexpr UINT CMD_RESET_ZOOM = 1023;
constexpr UINT CMD_ROTATE_CW = 1024;
constexpr UINT CMD_ROTATE_CCW = 1025;
constexpr UINT CMD_FLIP_H = 1026;
constexpr UINT CMD_FLIP_V = 1027;
constexpr UINT CMD_TOGGLE_HUD = 1028;
constexpr UINT CMD_ANIM_PLAY_PAUSE = 1029;
constexpr UINT CMD_SLIDESHOW_TOGGLE = 1030;
constexpr UINT CMD_SLIDESHOW_2S = 1031;
constexpr UINT CMD_SLIDESHOW_4S = 1032;
constexpr UINT CMD_SLIDESHOW_6S = 1033;
constexpr UINT CMD_SLIDESHOW_10S = 1034;
constexpr UINT CMD_SLIDESHOW_SHUFFLE = 1035;
constexpr UINT CMD_TOGGLE_MINIMAL_MODE = 1036;
constexpr UINT CMD_TOGGLE_FILENAMES = 1037;

constexpr wchar_t RENAME_DIALOG_CLASS[] = L"epsydo_rename_dialog";
constexpr int ID_RENAME_EDIT = 2101;
constexpr int ID_RENAME_OK = 2102;
constexpr int ID_RENAME_CANCEL = 2103;

bool gHasInheritedStderr = false;
void (*gFatalCrashCallback)(const CrashContext&) = nullptr;
std::filesystem::path gStderrLogPath;
std::filesystem::path gCrashDir;
std::atomic_flag gCrashHandlerEntered = ATOMIC_FLAG_INIT;

std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (needed <= 0) {
        codePage = CP_ACP;
        flags = 0;
        needed = MultiByteToWideChar(codePage, flags, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    }
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(codePage, flags, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string formatWinFileTime(const FILETIME& ft) {
    FILETIME localFt{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
        return {};
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u:%02u",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

uint64_t fileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

std::string formatLocalTimestampImpl(const bool filenameSafe) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[64];
    if (filenameSafe) {
        std::snprintf(buf, sizeof buf, "%04u%02u%02u-%02u%02u%02u",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    } else {
        std::snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    }
    return buf;
}

const char* exceptionCodeName(const DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
        case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT";
        case EXCEPTION_FLT_DENORMAL_OPERAND: return "EXCEPTION_FLT_DENORMAL_OPERAND";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
        case EXCEPTION_FLT_INEXACT_RESULT: return "EXCEPTION_FLT_INEXACT_RESULT";
        case EXCEPTION_FLT_INVALID_OPERATION: return "EXCEPTION_FLT_INVALID_OPERATION";
        case EXCEPTION_FLT_OVERFLOW: return "EXCEPTION_FLT_OVERFLOW";
        case EXCEPTION_FLT_STACK_CHECK: return "EXCEPTION_FLT_STACK_CHECK";
        case EXCEPTION_FLT_UNDERFLOW: return "EXCEPTION_FLT_UNDERFLOW";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
        case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
        case EXCEPTION_INT_OVERFLOW: return "EXCEPTION_INT_OVERFLOW";
        case EXCEPTION_INVALID_DISPOSITION: return "EXCEPTION_INVALID_DISPOSITION";
        case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
        case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
        case EXCEPTION_SINGLE_STEP: return "EXCEPTION_SINGLE_STEP";
        case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
        case 0xC0000374UL: return "STATUS_HEAP_CORRUPTION";
        case 0xC0000409UL: return "STATUS_STACK_BUFFER_OVERRUN";
        case 0xE06D7363UL: return "CPP_UNHANDLED_EXCEPTION";
        default: return "UNKNOWN_EXCEPTION";
    }
}

struct DbgHelpApi {
    HMODULE module = nullptr;
    using SymInitializeWFn = BOOL(WINAPI*)(HANDLE, PCWSTR, BOOL);
    using SymSetOptionsFn = DWORD(WINAPI*)(DWORD);
    using SymFromAddrFn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
    using SymGetLineFromAddr64Fn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD, PIMAGEHLP_LINE64);
    using StackWalk64Fn = BOOL(WINAPI*)(
            DWORD, HANDLE, HANDLE, LPSTACKFRAME64, PVOID,
            PREAD_PROCESS_MEMORY_ROUTINE64, PFUNCTION_TABLE_ACCESS_ROUTINE64,
            PGET_MODULE_BASE_ROUTINE64, PTRANSLATE_ADDRESS_ROUTINE64);
    using SymFunctionTableAccess64Fn = PVOID(WINAPI*)(HANDLE, DWORD64);
    using SymGetModuleBase64Fn = DWORD64(WINAPI*)(HANDLE, DWORD64);
    using MiniDumpWriteDumpFn = BOOL(WINAPI*)(
            HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
            PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION,
            PMINIDUMP_CALLBACK_INFORMATION);

    SymInitializeWFn symInitializeW = nullptr;
    SymSetOptionsFn symSetOptions = nullptr;
    SymFromAddrFn symFromAddr = nullptr;
    SymGetLineFromAddr64Fn symGetLineFromAddr64 = nullptr;
    StackWalk64Fn stackWalk64 = nullptr;
    SymFunctionTableAccess64Fn symFunctionTableAccess64 = nullptr;
    SymGetModuleBase64Fn symGetModuleBase64 = nullptr;
    MiniDumpWriteDumpFn miniDumpWriteDump = nullptr;
    bool symbolsInitialized = false;

    void load() {
        if (module != nullptr) return;
        module = LoadLibraryW(L"dbghelp.dll");
        if (module == nullptr) return;
        symInitializeW = reinterpret_cast<SymInitializeWFn>(GetProcAddress(module, "SymInitializeW"));
        symSetOptions = reinterpret_cast<SymSetOptionsFn>(GetProcAddress(module, "SymSetOptions"));
        symFromAddr = reinterpret_cast<SymFromAddrFn>(GetProcAddress(module, "SymFromAddr"));
        symGetLineFromAddr64 = reinterpret_cast<SymGetLineFromAddr64Fn>(GetProcAddress(module, "SymGetLineFromAddr64"));
        stackWalk64 = reinterpret_cast<StackWalk64Fn>(GetProcAddress(module, "StackWalk64"));
        symFunctionTableAccess64 = reinterpret_cast<SymFunctionTableAccess64Fn>(
                GetProcAddress(module, "SymFunctionTableAccess64"));
        symGetModuleBase64 = reinterpret_cast<SymGetModuleBase64Fn>(GetProcAddress(module, "SymGetModuleBase64"));
        miniDumpWriteDump = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(module, "MiniDumpWriteDump"));
    }

    void ensureSymbolsInitialized() {
        load();
        if (symbolsInitialized || symInitializeW == nullptr) return;
        if (symSetOptions != nullptr) {
            symSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        }
        std::wstring exeDir;
        std::wstring exeBuf(MAX_PATH, L'\0');
        const DWORD len = GetModuleFileNameW(nullptr, exeBuf.data(), static_cast<DWORD>(exeBuf.size()));
        if (len > 0 && len < exeBuf.size()) {
            exeBuf.resize(len);
            exeDir = std::filesystem::path(exeBuf).parent_path().wstring();
        }
        symbolsInitialized = symInitializeW(GetCurrentProcess(), exeDir.empty() ? nullptr : exeDir.c_str(), TRUE) != FALSE;
    }
};

DbgHelpApi& dbgHelp() {
    static DbgHelpApi api;
    return api;
}

std::string formatAddressWithModule(const DWORD64 addr) {
    char buf[128];
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(static_cast<uintptr_t>(addr)),
            &mod) && mod != nullptr) {
        wchar_t modPath[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(mod, modPath, MAX_PATH);
        std::string modName = "<module>";
        if (len > 0 && len < MAX_PATH) {
            modName = wideToUtf8(std::filesystem::path(modPath).filename().wstring());
        }
        const DWORD64 rva = addr - reinterpret_cast<DWORD64>(mod);
        std::snprintf(buf, sizeof buf, "%s+0x%llX [0x%016llX]",
                modName.c_str(),
                static_cast<unsigned long long>(rva),
                static_cast<unsigned long long>(addr));
        return buf;
    }
    std::snprintf(buf, sizeof buf, "0x%016llX", static_cast<unsigned long long>(addr));
    return buf;
}

std::string formatStackFrame(DbgHelpApi& api, HANDLE process, const int index, const DWORD64 addr) {
    std::ostringstream line;
    char idxBuf[16];
    std::snprintf(idxBuf, sizeof idxBuf, "  #%02d ", index);
    line << idxBuf;

    bool resolvedSymbol = false;
    if (api.symbolsInitialized && api.symFromAddr != nullptr) {
        alignas(SYMBOL_INFO) char symStorage[sizeof(SYMBOL_INFO) + 512]{};
        auto* sym = reinterpret_cast<PSYMBOL_INFO>(symStorage);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 511;
        DWORD64 displacement = 0;
        if (api.symFromAddr(process, addr, &displacement, sym)) {
            resolvedSymbol = true;
            std::string modPrefix;
            HMODULE mod = nullptr;
            if (GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(static_cast<uintptr_t>(addr)),
                    &mod) && mod != nullptr) {
                wchar_t modPath[MAX_PATH]{};
                const DWORD len = GetModuleFileNameW(mod, modPath, MAX_PATH);
                if (len > 0 && len < MAX_PATH) {
                    modPrefix = wideToUtf8(std::filesystem::path(modPath).filename().wstring()) + "!";
                }
            }
            char symOff[48];
            std::snprintf(symOff, sizeof symOff, "+0x%llX", static_cast<unsigned long long>(displacement));
            line << modPrefix << sym->Name << symOff;

            if (api.symGetLineFromAddr64 != nullptr) {
                IMAGEHLP_LINE64 lineInfo{};
                lineInfo.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
                DWORD lineDisp = 0;
                if (api.symGetLineFromAddr64(process, addr, &lineDisp, &lineInfo) && lineInfo.FileName != nullptr) {
                    line << " (" << lineInfo.FileName << ":" << lineInfo.LineNumber << ")";
                }
            }
            char addrBuf[32];
            std::snprintf(addrBuf, sizeof addrBuf, " [0x%016llX]", static_cast<unsigned long long>(addr));
            line << addrBuf;
        }
    }
    if (!resolvedSymbol) {
        line << formatAddressWithModule(addr);
    }
    return line.str();
}

std::string formatStackTraceFromContext(const CONTEXT* contextRecord, const int skipFrames) {
    DbgHelpApi& api = dbgHelp();
    api.ensureSymbolsInitialized();
    HANDLE process = GetCurrentProcess();
    HANDLE thread = GetCurrentThread();
    std::ostringstream out;

    constexpr int MAX_FRAMES = 48;
    int emitted = 0;

#if defined(_M_X64) || defined(__x86_64__)
    if (contextRecord != nullptr &&
        api.stackWalk64 != nullptr &&
        api.symFunctionTableAccess64 != nullptr &&
        api.symGetModuleBase64 != nullptr) {
        CONTEXT ctx = *contextRecord;
        STACKFRAME64 frame{};
        frame.AddrPC.Offset = ctx.Rip;
        frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = ctx.Rbp;
        frame.AddrFrame.Mode = AddrModeFlat;
        frame.AddrStack.Offset = ctx.Rsp;
        frame.AddrStack.Mode = AddrModeFlat;

        for (int i = 0; i < MAX_FRAMES + skipFrames; i++) {
            if (!api.stackWalk64(
                    IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &ctx,
                    nullptr, api.symFunctionTableAccess64, api.symGetModuleBase64, nullptr)) {
                break;
            }
            if (frame.AddrPC.Offset == 0) break;
            if (i < skipFrames) continue;
            out << formatStackFrame(api, process, emitted++, frame.AddrPC.Offset) << "\n";
        }
    }
#endif

    if (emitted == 0) {
        void* rawFrames[MAX_FRAMES]{};
        const USHORT captured = CaptureStackBackTrace(
                static_cast<DWORD>(std::max(0, skipFrames)), MAX_FRAMES, rawFrames, nullptr);
        for (USHORT i = 0; i < captured; i++) {
            out << formatStackFrame(api, process, emitted++,
                    reinterpret_cast<DWORD64>(rawFrames[i])) << "\n";
        }
    }

    if (emitted == 0) {
        out << "  <stack trace unavailable>\n";
    }
    return out.str();
}

std::filesystem::path writeMiniDumpImpl(
        const std::filesystem::path& crashDir,
        const std::string& baseName,
        EXCEPTION_POINTERS* exceptionPointers) {
    if (crashDir.empty()) return {};
    DbgHelpApi& api = dbgHelp();
    api.load();
    if (api.miniDumpWriteDump == nullptr) return {};

    std::error_code ec;
    std::filesystem::create_directories(crashDir, ec);
    const std::filesystem::path dumpPath = crashDir / (baseName + ".dmp");
    HANDLE file = CreateFileW(
            dumpPath.c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }

    MINIDUMP_EXCEPTION_INFORMATION exInfo{};
    PMINIDUMP_EXCEPTION_INFORMATION exInfoPtr = nullptr;
    if (exceptionPointers != nullptr) {
        exInfo.ThreadId = GetCurrentThreadId();
        exInfo.ExceptionPointers = exceptionPointers;
        exInfo.ClientPointers = FALSE;
        exInfoPtr = &exInfo;
    }

    const MINIDUMP_TYPE dumpType = static_cast<MINIDUMP_TYPE>(
            MiniDumpNormal |
            MiniDumpWithThreadInfo |
            MiniDumpWithIndirectlyReferencedMemory |
            MiniDumpWithUnloadedModules);
    const BOOL ok = api.miniDumpWriteDump(
            GetCurrentProcess(),
            GetCurrentProcessId(),
            file,
            dumpType,
            exInfoPtr,
            nullptr,
            nullptr);
    CloseHandle(file);
    if (!ok) {
        std::filesystem::remove(dumpPath, ec);
        return {};
    }
    return dumpPath;
}

void enterFatalHandlerOrWait() {
    if (gCrashHandlerEntered.test_and_set()) {
        // Another thread is already writing the crash log & minidump; wait rather than racing _Exit(1).
        Sleep(10000);
        std::_Exit(1);
    }
}

void reportSignalCrash(const char* signalName) {
    enterFatalHandlerOrWait();
    CrashContext ctx;
    const std::string baseName = "crash-" + formatLocalTimestampImpl(true) +
            "-pid" + std::to_string(GetCurrentProcessId());
    ctx.reason = std::string("Fatal signal ") + signalName;
    std::ostringstream details;
    details << "Process ID: " << GetCurrentProcessId() << "\n";
    details << "Thread ID: " << GetCurrentThreadId() << "\n";
    details << "Stack trace:\n" << captureCurrentStackTrace(2);
    ctx.details = details.str();
    ctx.dumpPath = writeMiniDumpImpl(gCrashDir, baseName, nullptr);
    if (gFatalCrashCallback != nullptr) {
        gFatalCrashCallback(ctx);
    }
    std::_Exit(1);
}

void onFatalSignal(const int sig) {
    const char* name = "UNKNOWN";
    switch (sig) {
        case SIGABRT: name = "SIGABRT"; break;
        case SIGSEGV: name = "SIGSEGV"; break;
        case SIGFPE: name = "SIGFPE"; break;
        case SIGILL: name = "SIGILL"; break;
        default: break;
    }
    reportSignalCrash(name);
}

void onInvalidParameter(
        const wchar_t* expression,
        const wchar_t* function,
        const wchar_t* file,
        const unsigned int line,
        uintptr_t) {
    enterFatalHandlerOrWait();
    CrashContext ctx;
    const std::string baseName = "crash-" + formatLocalTimestampImpl(true) +
            "-pid" + std::to_string(GetCurrentProcessId());
    ctx.reason = "CRT invalid parameter error";
    std::ostringstream details;
    details << "Process ID: " << GetCurrentProcessId() << "\n";
    details << "Thread ID: " << GetCurrentThreadId() << "\n";
    if (expression != nullptr && *expression != L'\0') {
        details << "Expression: " << wideToUtf8(expression) << "\n";
    }
    if (function != nullptr && *function != L'\0') {
        details << "Function: " << wideToUtf8(function) << "\n";
    }
    if (file != nullptr && *file != L'\0') {
        details << "Location: " << wideToUtf8(file) << ":" << line << "\n";
    }
    details << "Stack trace:\n" << captureCurrentStackTrace(2);
    ctx.details = details.str();
    ctx.dumpPath = writeMiniDumpImpl(gCrashDir, baseName, nullptr);
    if (gFatalCrashCallback != nullptr) {
        gFatalCrashCallback(ctx);
    }
    std::_Exit(1);
}

void onPureCall() {
    enterFatalHandlerOrWait();
    CrashContext ctx;
    const std::string baseName = "crash-" + formatLocalTimestampImpl(true) +
            "-pid" + std::to_string(GetCurrentProcessId());
    ctx.reason = "Pure virtual function call";
    std::ostringstream details;
    details << "Process ID: " << GetCurrentProcessId() << "\n";
    details << "Thread ID: " << GetCurrentThreadId() << "\n";
    details << "Stack trace:\n" << captureCurrentStackTrace(2);
    ctx.details = details.str();
    ctx.dumpPath = writeMiniDumpImpl(gCrashDir, baseName, nullptr);
    if (gFatalCrashCallback != nullptr) {
        gFatalCrashCallback(ctx);
    }
    std::_Exit(1);
}

void onTerminate() {
    enterFatalHandlerOrWait();
    CrashContext ctx;
    const std::string baseName = "crash-" + formatLocalTimestampImpl(true) +
            "-pid" + std::to_string(GetCurrentProcessId());
    ctx.reason = "Unhandled C++ exception (std::terminate)";
    std::ostringstream details;
    details << "Process ID: " << GetCurrentProcessId() << "\n";
    details << "Thread ID: " << GetCurrentThreadId() << "\n";
    if (const std::exception_ptr ep = std::current_exception()) {
        try {
            std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            details << "Exception: " << e.what() << "\n";
        } catch (...) {
            details << "Exception: (unknown non-std::exception)\n";
        }
    }
    details << "Stack trace:\n" << captureCurrentStackTrace(2);
    ctx.details = details.str();
    ctx.dumpPath = writeMiniDumpImpl(gCrashDir, baseName, nullptr);
    if (gFatalCrashCallback != nullptr) {
        gFatalCrashCallback(ctx);
    }
    std::_Exit(1);
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS* info) {
    enterFatalHandlerOrWait();
    const DWORD exceptionCode = (info != nullptr && info->ExceptionRecord != nullptr)
            ? info->ExceptionRecord->ExceptionCode
            : 0UL;
    const DWORD64 exceptionAddr = (info != nullptr && info->ExceptionRecord != nullptr)
            ? reinterpret_cast<DWORD64>(info->ExceptionRecord->ExceptionAddress)
            : 0ULL;

    char header[160];
    std::snprintf(header, sizeof header, "Unhandled Windows exception %s (0x%08lX)",
            exceptionCodeName(exceptionCode), static_cast<unsigned long>(exceptionCode));

    std::ostringstream details;
    details << "Process ID: " << GetCurrentProcessId() << "\n";
    details << "Thread ID: " << GetCurrentThreadId() << "\n";
    details << "Exception Code: 0x";
    char hexCode[32];
    std::snprintf(hexCode, sizeof hexCode, "%08lX (%s)",
            static_cast<unsigned long>(exceptionCode), exceptionCodeName(exceptionCode));
    details << hexCode << "\n";
    if (exceptionAddr != 0) {
        details << "Faulting Address: " << formatAddressWithModule(exceptionAddr) << "\n";
    }
    if (info != nullptr && info->ExceptionRecord != nullptr &&
        (exceptionCode == EXCEPTION_ACCESS_VIOLATION || exceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        info->ExceptionRecord->NumberParameters >= 2) {
        const ULONG_PTR op = info->ExceptionRecord->ExceptionInformation[0];
        const ULONG_PTR targetAddr = info->ExceptionRecord->ExceptionInformation[1];
        const char* opStr = (op == 0) ? "READ" : (op == 1 ? "WRITE" : (op == 8 ? "DEP/EXECUTE" : "ACCESS"));
        char avBuf[128];
        std::snprintf(avBuf, sizeof avBuf, "Access Violation: %s at 0x%016llX",
                opStr, static_cast<unsigned long long>(targetAddr));
        details << avBuf << "\n";
    }
#if defined(_M_X64) || defined(__x86_64__)
    if (info != nullptr && info->ContextRecord != nullptr) {
        const CONTEXT* c = info->ContextRecord;
        char regs[256];
        std::snprintf(regs, sizeof regs,
                "Registers: RIP=0x%016llX RSP=0x%016llX RBP=0x%016llX RAX=0x%016llX RBX=0x%016llX RCX=0x%016llX RDX=0x%016llX",
                static_cast<unsigned long long>(c->Rip),
                static_cast<unsigned long long>(c->Rsp),
                static_cast<unsigned long long>(c->Rbp),
                static_cast<unsigned long long>(c->Rax),
                static_cast<unsigned long long>(c->Rbx),
                static_cast<unsigned long long>(c->Rcx),
                static_cast<unsigned long long>(c->Rdx));
        details << regs << "\n";
    }
#endif
    details << "Stack trace:\n"
            << formatStackTraceFromContext(info != nullptr ? info->ContextRecord : nullptr, 0);

    const std::string baseName = "crash-" + formatLocalTimestampImpl(true) +
            "-pid" + std::to_string(GetCurrentProcessId());
    CrashContext ctx;
    ctx.reason = header;
    ctx.details = details.str();
    ctx.dumpPath = writeMiniDumpImpl(gCrashDir, baseName, info);

    if (gFatalCrashCallback != nullptr) {
        gFatalCrashCallback(ctx);
    }
    std::_Exit(1);
}

DWORD CALLBACK moveFileProgressCallback(
        LARGE_INTEGER totalFileSize,
        LARGE_INTEGER totalBytesTransferred,
        LARGE_INTEGER,
        LARGE_INTEGER,
        DWORD,
        DWORD,
        HANDLE,
        HANDLE,
        LPVOID lpData) {
    auto* ctx = static_cast<MoveProgressCallbacks*>(lpData);
    if (ctx != nullptr) {
        if (ctx->cancelRequested != nullptr && ctx->cancelRequested->load(std::memory_order_relaxed)) {
            return PROGRESS_CANCEL;
        }
        if (ctx->subProgress0To1000 != nullptr && totalFileSize.QuadPart > 0) {
            const double frac = std::clamp(
                    static_cast<double>(totalBytesTransferred.QuadPart) /
                    static_cast<double>(totalFileSize.QuadPart),
                    0.0, 1.0);
            ctx->subProgress0To1000->store(static_cast<int>(std::lround(frac * 1000.0)), std::memory_order_relaxed);
        }
    }
    return PROGRESS_CONTINUE;
}

void applyImmersiveDarkTitleBar(HWND hwnd, const bool darkMode) {
    if (hwnd == nullptr) return;
    const BOOL useDark = darkMode ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &useDark, sizeof(useDark)))) {
        DwmSetWindowAttribute(hwnd, 19, &useDark, sizeof(useDark));
    }
}

HWND hwndOf(GLFWwindow* window) {
    return window != nullptr ? glfwGetWin32Window(window) : nullptr;
}

}  // namespace

// ---- Paths, Arguments, Console, & Crash Handling ----

std::filesystem::path userHomeDir() {
    if (const wchar_t* profile = _wgetenv(L"USERPROFILE"); profile != nullptr && *profile != L'\0') {
        return std::filesystem::path(profile);
    }
    const wchar_t* drive = _wgetenv(L"HOMEDRIVE");
    const wchar_t* path = _wgetenv(L"HOMEPATH");
    if (drive != nullptr && path != nullptr) {
        return std::filesystem::path(std::wstring(drive) + std::wstring(path));
    }
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &known)) && known != nullptr) {
        std::filesystem::path res(known);
        CoTaskMemFree(known);
        return res;
    }
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec);
}

std::filesystem::path defaultUiFontPath() {
    wchar_t winDir[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path fontsDir = (len > 0 && len < MAX_PATH)
            ? (std::filesystem::path(winDir) / L"Fonts")
            : std::filesystem::path(L"C:\\Windows\\Fonts");
    const wchar_t* candidates[] = {
        L"segoeui.ttf",
        L"SegUIVar.ttf",
        L"arial.ttf",
        L"tahoma.ttf",
    };
    std::error_code ec;
    for (const wchar_t* name : candidates) {
        const std::filesystem::path p = fontsDir / name;
        if (std::filesystem::exists(p, ec) && !ec) {
            return p;
        }
        ec.clear();
    }
    return fontsDir / L"segoeui.ttf";
}

std::filesystem::path defaultUiIconFontPath() {
    wchar_t winDir[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path fontsDir = (len > 0 && len < MAX_PATH)
            ? (std::filesystem::path(winDir) / L"Fonts")
            : std::filesystem::path(L"C:\\Windows\\Fonts");
    const wchar_t* candidates[] = {
        L"SegoeIcons.ttf",  // Windows 11 Segoe Fluent Icons
        L"segmdl2.ttf",     // Windows 10 Segoe MDL2 Assets fallback
    };
    std::error_code ec;
    for (const wchar_t* name : candidates) {
        const std::filesystem::path p = fontsDir / name;
        if (std::filesystem::exists(p, ec) && !ec) {
            return p;
        }
        ec.clear();
    }
    return {};
}

std::filesystem::path epsydoHomeDir() {
    return userHomeDir() / L".epsydo";
}

std::filesystem::path epsydoLogDir() {
    const std::filesystem::path dir = epsydoHomeDir() / L"log";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::vector<std::string> commandLineArgs(int, char**) {
    std::vector<std::string> args;
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr) return args;
    for (int i = 1; i < wargc; i++) {
        if (wargv[i] != nullptr) {
            args.push_back(wideToUtf8(std::wstring(wargv[i])));
        }
    }
    LocalFree(wargv);
    return args;
}

uint32_t currentProcessId() {
    return static_cast<uint32_t>(GetCurrentProcessId());
}

uint32_t currentThreadId() {
    return static_cast<uint32_t>(GetCurrentThreadId());
}

void setCurrentThreadLowPriority() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
}

std::string formatLocalTimestamp(const bool filenameSafe) {
    return formatLocalTimestampImpl(filenameSafe);
}

void initConsoleState() {
    HANDLE inheritedStderr = GetStdHandle(STD_ERROR_HANDLE);
    gHasInheritedStderr = inheritedStderr != nullptr && inheritedStderr != INVALID_HANDLE_VALUE;
}

void installCrashHandlers(
        const std::filesystem::path& stderrLogPath,
        const std::filesystem::path& crashDir,
        void (*onFatalCrash)(const CrashContext&)) {
    gStderrLogPath = stderrLogPath;
    gCrashDir = crashDir;
    gFatalCrashCallback = onFatalCrash;
    if (!gHasInheritedStderr && !stderrLogPath.empty()) {
        _wfreopen(stderrLogPath.c_str(), L"w", stderr);
    }
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_invalid_parameter_handler(onInvalidParameter);
    _set_purecall_handler(onPureCall);
    std::set_terminate(onTerminate);
    std::signal(SIGABRT, onFatalSignal);
    std::signal(SIGSEGV, onFatalSignal);
    std::signal(SIGFPE, onFatalSignal);
    std::signal(SIGILL, onFatalSignal);
    SetUnhandledExceptionFilter(onUnhandledException);
}

std::string readCapturedStderr(const std::filesystem::path& stderrLogPath) {
    if (gHasInheritedStderr || stderrLogPath.empty()) return "";
    std::fflush(stderr);
    std::ifstream in(stderrLogPath);
    if (!in) return "";
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}

std::string finishStderrCapture(const std::filesystem::path& stderrLogPath) {
    if (gHasInheritedStderr || stderrLogPath.empty()) return "";
    std::fflush(stderr);
    std::string captured = readCapturedStderr(stderrLogPath);
    _wfreopen(L"NUL", L"w", stderr);
    std::error_code ec;
    std::filesystem::remove(stderrLogPath, ec);
    return captured;
}

std::string captureCurrentStackTrace(const int skipFrames) {
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    return formatStackTraceFromContext(&ctx, skipFrames);
}

std::filesystem::path writeCrashMiniDump(const std::filesystem::path& crashDir, const std::string& baseName) {
    return writeMiniDumpImpl(crashDir, baseName, nullptr);
}

std::string toPlatformLineEndings(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 32);
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\r') {
            out += "\r\n";
            if (i + 1 < text.size() && text[i + 1] == '\n') i++;
        } else if (text[i] == '\n') {
            out += "\r\n";
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

bool writeConsole(const std::string& text) {
    std::string formatted = toPlatformLineEndings(text);
    // Always terminate console messages with a CRLF so the terminal prompt never runs onto the same line.
    if (!formatted.empty() && (formatted.size() < 2 || formatted.compare(formatted.size() - 2, 2, "\r\n") != 0)) {
        formatted += "\r\n";
    }
    if (gHasInheritedStderr) {
        HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (WriteFile(handle, formatted.data(), static_cast<DWORD>(formatted.size()), &written, nullptr) &&
                written > 0) {
                return true;
            }
        }
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        bool wrote = false;
        HWND consoleWnd = GetConsoleWindow();
        if (consoleWnd != nullptr && IsWindowVisible(consoleWnd)) {
            HANDLE console = CreateFileA("CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (console != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                wrote = WriteFile(console, formatted.data(), static_cast<DWORD>(formatted.size()), &written, nullptr) != 0
                        && written > 0;
                CloseHandle(console);
            }
        }
        FreeConsole();
        return wrote;
    }
    return false;
}

void showMessageDialog(GLFWwindow* ownerWindow, const std::string& title, const std::string& message, const bool isError) {
    const std::wstring wTitle = utf8ToWide(title);
    const std::wstring wMsg = utf8ToWide(message);
    UINT flags = MB_OK | (isError ? MB_ICONERROR : MB_ICONINFORMATION);
    if (ownerWindow == nullptr) flags |= MB_TOPMOST;
    MessageBoxW(hwndOf(ownerWindow), wMsg.c_str(), wTitle.c_str(), flags);
}

bool showConfirmYesNoDialog(GLFWwindow* ownerWindow, const std::string& title, const std::string& message) {
    const std::wstring wTitle = utf8ToWide(title);
    const std::wstring wMsg = utf8ToWide(message);
    return MessageBoxW(hwndOf(ownerWindow), wMsg.c_str(), wTitle.c_str(),
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}

// ---- System & Filesystem Utilities ----

bool isSystemDarkMode() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const LONG status = RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme",
            RRF_RT_REG_DWORD,
            nullptr,
            &value,
            &size);
    return status == ERROR_SUCCESS && value == 0;
}

SystemThemeInfo querySystemThemeInfo() {
    SystemThemeInfo info;
    info.darkMode = isSystemDarkMode();

    DWORD regAccent = 0;
    DWORD size = sizeof(regAccent);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
            L"AccentColor", RRF_RT_REG_DWORD, nullptr, &regAccent, &size) == ERROR_SUCCESS) {
        // AccentColor is stored as ABGR in the registry.
        info.accentR = static_cast<uint8_t>(regAccent & 0xFFu);
        info.accentG = static_cast<uint8_t>((regAccent >> 8) & 0xFFu);
        info.accentB = static_cast<uint8_t>((regAccent >> 16) & 0xFFu);
    } else {
        DWORD colorization = 0;
        BOOL opaque = FALSE;
        if (SUCCEEDED(DwmGetColorizationColor(&colorization, &opaque))) {
            info.accentR = static_cast<uint8_t>((colorization >> 16) & 0xFFu);
            info.accentG = static_cast<uint8_t>((colorization >> 8) & 0xFFu);
            info.accentB = static_cast<uint8_t>(colorization & 0xFFu);
        }
    }

    DWORD prevalence = 0;
    size = sizeof(prevalence);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
            L"ColorPrevalence", RRF_RT_REG_DWORD, nullptr, &prevalence, &size) == ERROR_SUCCESS) {
        info.accentOnBorder = (prevalence != 0);
    }
    return info;
}

Rect monitorBoundsAtCursor() {
    Rect out{0, 0, 1920, 1080};
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        pt = {0, 0};
    }
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
        out.x = mi.rcMonitor.left;
        out.y = mi.rcMonitor.top;
        out.width = mi.rcMonitor.right - mi.rcMonitor.left;
        out.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    }
    return out;
}

Rect monitorWorkAreaAtPoint(const int screenX, const int screenY) {
    Rect out{0, 0, 1920, 1080};
    POINT pt{screenX, screenY};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
        out.x = mi.rcWork.left;
        out.y = mi.rcWork.top;
        out.width = mi.rcWork.right - mi.rcWork.left;
        out.height = mi.rcWork.bottom - mi.rcWork.top;
    }
    return out;
}

Rect monitorWorkAreaAtCursor() {
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        pt = {0, 0};
    }
    return monitorWorkAreaAtPoint(pt.x, pt.y);
}

bool cursorScreenPos(int& outX, int& outY) {
    POINT pt{};
    if (!GetCursorPos(&pt)) return false;
    outX = pt.x;
    outY = pt.y;
    return true;
}

bool isPrimaryMouseButtonDown() {
    const int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

bool isControlKeyDown() {
    return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
}

bool launchSelfInstance(const std::vector<std::string>& args) {
    std::wstring exeBuf(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, exeBuf.data(), static_cast<DWORD>(exeBuf.size()));
    if (len == 0 || len >= exeBuf.size()) return false;
    exeBuf.resize(len);

    auto quoteArg = [](const std::wstring& s) -> std::wstring {
        if (!s.empty() && s.find_first_of(L" \t\n\v\"") == std::wstring::npos && s.back() != L'\\') {
            return s;
        }
        std::wstring out;
        out.push_back(L'"');
        size_t backslashes = 0;
        for (const wchar_t ch : s) {
            if (ch == L'\\') {
                backslashes++;
            } else if (ch == L'"') {
                out.append(backslashes * 2 + 1, L'\\');
                out.push_back(L'"');
                backslashes = 0;
            } else {
                out.append(backslashes, L'\\');
                out.push_back(ch);
                backslashes = 0;
            }
        }
        out.append(backslashes * 2, L'\\');
        out.push_back(L'"');
        return out;
    };

    std::wstring cmdLine = quoteArg(exeBuf);
    for (const std::string& a : args) {
        cmdLine.push_back(L' ');
        cmdLine += quoteArg(utf8ToWide(a));
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');
    if (!CreateProcessW(
            exeBuf.c_str(),
            mutableCmd.data(),
            nullptr, nullptr, FALSE,
            CREATE_DEFAULT_ERROR_MODE,
            nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool isHiddenDirectory(const std::filesystem::path& dirPath) {
    const DWORD attrs = GetFileAttributesW(dirPath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN) != 0;
}

bool isHiddenFile(const std::filesystem::path& filePath) {
    const DWORD attrs = GetFileAttributesW(filePath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    return (attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
}

bool replaceFileAtomic(const std::filesystem::path& tempPath, const std::filesystem::path& targetPath) {
    if (!MoveFileExW(tempPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ec;
        std::filesystem::remove(tempPath, ec);
        return false;
    }
    return true;
}

FileTimes queryFileTimes(const std::filesystem::path& filePath) {
    FileTimes result;
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &attr)) {
        return result;
    }
    if ((attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return result;
    }
    result.valid = true;
    result.sizeBytes = (static_cast<uint64_t>(attr.nFileSizeHigh) << 32) | static_cast<uint64_t>(attr.nFileSizeLow);
    result.lastWriteTicks = fileTimeToU64(attr.ftLastWriteTime);
    result.creationTicks = fileTimeToU64(attr.ftCreationTime);
    result.modifiedLocalText = formatWinFileTime(attr.ftLastWriteTime);
    result.createdLocalText = formatWinFileTime(attr.ftCreationTime);
    return result;
}

std::string utf16BytesToUtf8(const uint8_t* data, const size_t byteLen, const bool littleEndian) {
    const size_t wcharCount = byteLen / 2u;
    if (data == nullptr || wcharCount == 0) return {};
    std::wstring wide;
    wide.reserve(wcharCount);
    for (size_t i = 0; i < wcharCount; i++) {
        const uint16_t code = littleEndian
                ? static_cast<uint16_t>(data[i * 2u] | (static_cast<uint16_t>(data[i * 2u + 1u]) << 8))
                : static_cast<uint16_t>((static_cast<uint16_t>(data[i * 2u]) << 8) | data[i * 2u + 1u]);
        if (code == 0) break;
        wide.push_back(static_cast<wchar_t>(code));
    }
    return wideToUtf8(wide);
}

int caseInsensitiveCompare(const std::string& a, const std::string& b) {
    const std::wstring wa = utf8ToWide(a);
    const std::wstring wb = utf8ToWide(b);
    return _wcsicmp(wa.c_str(), wb.c_str());
}

// ---- Clipboard, Shell, & File Operations ----

bool copyTextToClipboard(GLFWwindow* window, const std::string& utf8Text) {
    const std::wstring text = utf8ToWide(utf8Text);
    if (!OpenClipboard(hwndOf(window))) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem == nullptr) {
        CloseClipboard();
        return false;
    }
    if (void* dst = GlobalLock(mem)) {
        std::memcpy(dst, text.c_str(), bytes);
        GlobalUnlock(mem);
        if (SetClipboardData(CF_UNICODETEXT, mem) == nullptr) {
            GlobalFree(mem);
            CloseClipboard();
            return false;
        }
    } else {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

bool copyRgbaImageToClipboard(GLFWwindow* window, const uint8_t* rgba, const int width, const int height) {
    if (rgba == nullptr || width <= 0 || height <= 0) return false;
    const size_t pixelBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + pixelBytes;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (mem == nullptr) return false;

    auto* base = static_cast<uint8_t*>(GlobalLock(mem));
    if (base == nullptr) {
        GlobalFree(mem);
        return false;
    }

    BITMAPINFOHEADER header{};
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = width;
    header.biHeight = height;  // Bottom-up 32-bit BGRA DIB
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(pixelBytes);
    std::memcpy(base, &header, sizeof(header));

    uint8_t* dstPixels = base + sizeof(header);
    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    for (int y = 0; y < height; y++) {
        const uint8_t* srcRow = rgba + static_cast<size_t>(height - 1 - y) * rowBytes;
        uint8_t* dstRow = dstPixels + static_cast<size_t>(y) * rowBytes;
        for (int x = 0; x < width; x++) {
            const size_t o = static_cast<size_t>(x) * 4u;
            dstRow[o + 0] = srcRow[o + 2];  // B
            dstRow[o + 1] = srcRow[o + 1];  // G
            dstRow[o + 2] = srcRow[o + 0];  // R
            dstRow[o + 3] = srcRow[o + 3];  // A
        }
    }
    GlobalUnlock(mem);

    if (!OpenClipboard(hwndOf(window))) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    if (SetClipboardData(CF_DIB, mem) == nullptr) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

void revealInFileManager(const std::filesystem::path& filePath) {
    if (filePath.empty()) return;
    const std::filesystem::path full = resolveFullPath(filePath);
    const std::wstring args = L"/select,\"" + full.wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

bool openFileWithDefaultApp(const std::filesystem::path& filePath) {
    if (filePath.empty()) return false;
    const std::filesystem::path full = resolveFullPath(filePath);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = full.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

std::optional<std::filesystem::path> createNewSubfolder(const std::filesystem::path& parentDir) {
    if (parentDir.empty()) return std::nullopt;
    std::error_code ec;
    for (int idx = 1; idx < 1000; idx++) {
        const std::wstring name = (idx == 1)
                ? L"New folder"
                : (L"New folder (" + std::to_wstring(idx) + L")");
        const std::filesystem::path candidate = parentDir / name;
        if (!std::filesystem::exists(candidate, ec) && !ec) {
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                return candidate;
            }
            return std::nullopt;
        }
        ec.clear();
    }
    return std::nullopt;
}

namespace {

struct ScopedComSta {
    bool uninit = false;
    ScopedComSta() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        uninit = SUCCEEDED(hr);
    }
    ~ScopedComSta() {
        if (uninit) CoUninitialize();
    }
};

RgbaBitmap hbitmapToRgba(HBITMAP hbm) {
    RgbaBitmap out;
    if (hbm == nullptr) return out;
    BITMAP bm{};
    if (GetObjectW(hbm, sizeof(bm), &bm) == 0 ||
        bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 8192 || bm.bmHeight > 8192) {
        return out;
    }

    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> bgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    HDC hdc = GetDC(nullptr);
    if (hdc == nullptr) return out;
    const int lines = GetDIBits(hdc, hbm, 0, static_cast<UINT>(h), bgra.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    if (lines == 0) return out;

    bool anyAlpha = false;
    for (size_t i = 3; i < bgra.size(); i += 4) {
        if (bgra[i] != 0) {
            anyAlpha = true;
            break;
        }
    }

    out.width = w;
    out.height = h;
    out.rgba.resize(bgra.size());
    for (size_t i = 0; i < bgra.size(); i += 4) {
        uint8_t b = bgra[i + 0];
        uint8_t g = bgra[i + 1];
        uint8_t r = bgra[i + 2];
        uint8_t a = anyAlpha ? bgra[i + 3] : 255;
        // Shell bitmaps are premultiplied BGRA; unpremultiply to straight RGBA for consistent blending.
        if (anyAlpha && a > 0 && a < 255) {
            r = static_cast<uint8_t>(std::min(255u, (static_cast<unsigned>(r) * 255u + a / 2u) / a));
            g = static_cast<uint8_t>(std::min(255u, (static_cast<unsigned>(g) * 255u + a / 2u) / a));
            b = static_cast<uint8_t>(std::min(255u, (static_cast<unsigned>(b) * 255u + a / 2u) / a));
        }
        out.rgba[i + 0] = r;
        out.rgba[i + 1] = g;
        out.rgba[i + 2] = b;
        out.rgba[i + 3] = a;
    }
    return out;
}

std::vector<uint8_t> serializePidl(PCIDLIST_ABSOLUTE pidl) {
    if (pidl == nullptr) return {};
    const UINT bytes = ILGetSize(pidl);
    if (bytes == 0) return {};
    std::vector<uint8_t> out(bytes);
    std::memcpy(out.data(), pidl, bytes);
    return out;
}

PIDLIST_ABSOLUTE deserializePidl(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 2) return nullptr;
    auto* pidl = static_cast<PIDLIST_ABSOLUTE>(CoTaskMemAlloc(bytes.size()));
    if (pidl == nullptr) return nullptr;
    std::memcpy(pidl, bytes.data(), bytes.size());
    return pidl;
}

std::string shellDisplayName(IShellFolder* folder, PCUITEMID_CHILD child, const SHGDNF flags) {
    if (folder == nullptr) return {};
    STRRET strret{};
    if (FAILED(folder->GetDisplayNameOf(child, flags, &strret))) return {};
    PWSTR outStr = nullptr;
    if (FAILED(StrRetToStrW(&strret, child, &outStr)) || outStr == nullptr) return {};
    std::string utf8 = wideToUtf8(std::wstring(outStr));
    CoTaskMemFree(outStr);
    return utf8;
}

std::string shellItemDisplayName(IShellItem* item, const SIGDN sigdn) {
    if (item == nullptr) return {};
    PWSTR outStr = nullptr;
    if (FAILED(item->GetDisplayName(sigdn, &outStr)) || outStr == nullptr) return {};
    std::string utf8 = wideToUtf8(std::wstring(outStr));
    CoTaskMemFree(outStr);
    return utf8;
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

    IShellItem* item = nullptr;
    if (SUCCEEDED(SHCreateItemFromIDList(absPidl, IID_PPV_ARGS(&item))) && item != nullptr) {
        node.label = shellItemDisplayName(item, SIGDN_NORMALDISPLAY);
        const std::string fsStr = shellItemDisplayName(item, SIGDN_FILESYSPATH);
        if (!fsStr.empty()) {
            node.fsPath = std::filesystem::path(utf8ToWide(fsStr));
            node.iconKey = "fs:" + fsStr;
        } else {
            const std::string parseStr = shellItemDisplayName(item, SIGDN_DESKTOPABSOLUTEPARSING);
            node.iconKey = !parseStr.empty() ? ("shell:" + parseStr) : ("pidl:" + std::to_string(node.id));
        }

        SFGAOF attrs = 0;
        if (SUCCEEDED(item->GetAttributes(
                SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_FILESYSTEM | SFGAO_STREAM, &attrs))) {
            node.hasChildren = ((attrs & SFGAO_HASSUBFOLDER) != 0) && ((attrs & SFGAO_STREAM) == 0);
            if (isHomeRoot) node.hasChildren = true;
            node.isVirtualLink = node.fsPath.empty();
        }
        item->Release();
    }
    return node;
}

// Leaf SEH-protected helper (no C++ destructors in frame) so buggy/corrupt third-party
// Windows Shell thumbnail extensions (SVG/AI/EPS/PDF/video codecs) can never crash the process.
bool extractShellHbitmapSeh(
        const wchar_t* fullPath,
        const int maxDim,
        const ShellThumbMode mode,
        HBITMAP* outHbm,
        bool* outIsThumbnail) {
    if (fullPath == nullptr || outHbm == nullptr || outIsThumbnail == nullptr) return false;
    *outHbm = nullptr;
    *outIsThumbnail = false;
    __try {
        const DWORD attrs = GetFileAttributesW(fullPath);
        const bool isCloudPlaceholder =
                (attrs != INVALID_FILE_ATTRIBUTES) &&
                ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0);

        IShellItemImageFactory* factory = nullptr;
        if (FAILED(SHCreateItemFromParsingName(fullPath, nullptr, IID_PPV_ARGS(&factory))) || factory == nullptr) {
            return false;
        }
        SIZE sz{maxDim, maxDim};
        HBITMAP hbm = nullptr;
        HRESULT hr = E_FAIL;
        bool isThumb = false;
        const int cacheFlag = (isCloudPlaceholder || mode == ShellThumbMode::CacheOnly)
                ? SIIGBF_INCACHEONLY
                : 0;

        if (mode == ShellThumbMode::CacheOnly) {
            hr = factory->GetImage(
                    sz, SIIGBF_THUMBNAILONLY | SIIGBF_INCACHEONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hbm);
            isThumb = SUCCEEDED(hr) && hbm != nullptr;
        } else if (mode == ShellThumbMode::PreferThumbnail) {
            hr = factory->GetImage(
                    sz, SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK | cacheFlag, &hbm);
            if (SUCCEEDED(hr) && hbm != nullptr) {
                isThumb = true;
            } else {
                hbm = nullptr;
                hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
                isThumb = false;
            }
        } else {
            hr = factory->GetImage(
                    sz, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK | cacheFlag, &hbm);
            if (SUCCEEDED(hr) && hbm != nullptr) {
                isThumb = true;
            } else {
                hbm = nullptr;
                hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
                isThumb = false;
            }
        }
        factory->Release();
        if (SUCCEEDED(hr) && hbm != nullptr) {
            *outHbm = hbm;
            *outIsThumbnail = isThumb;
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

RgbaBitmap hiconToRgba(HICON hIcon) {
    RgbaBitmap out;
    if (hIcon == nullptr) return out;
    ICONINFO ii{};
    if (!GetIconInfo(hIcon, &ii)) return out;

    auto cleanup = [&]() {
        if (ii.hbmColor != nullptr) DeleteObject(ii.hbmColor);
        if (ii.hbmMask != nullptr) DeleteObject(ii.hbmMask);
    };

    if (ii.hbmColor == nullptr) {
        cleanup();
        return out;
    }

    BITMAP bm{};
    if (GetObjectW(ii.hbmColor, sizeof(bm), &bm) == 0 ||
        bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 4096 || bm.bmHeight > 4096) {
        cleanup();
        return out;
    }

    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> colorBgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    HDC hdc = GetDC(nullptr);
    if (hdc == nullptr) {
        cleanup();
        return out;
    }
    const int lines = GetDIBits(hdc, ii.hbmColor, 0, static_cast<UINT>(h), colorBgra.data(), &bi, DIB_RGB_COLORS);
    std::vector<uint8_t> maskBgra;
    bool hasAlpha = false;
    if (lines > 0) {
        for (size_t i = 3; i < colorBgra.size(); i += 4) {
            if (colorBgra[i] != 0) {
                hasAlpha = true;
                break;
            }
        }
        if (!hasAlpha && ii.hbmMask != nullptr) {
            maskBgra.resize(colorBgra.size(), 0);
            if (GetDIBits(hdc, ii.hbmMask, 0, static_cast<UINT>(h), maskBgra.data(), &bi, DIB_RGB_COLORS) == 0) {
                maskBgra.clear();
            }
        }
    }
    ReleaseDC(nullptr, hdc);
    cleanup();
    if (lines == 0) return out;

    out.width = w;
    out.height = h;
    out.rgba.resize(colorBgra.size());
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            const uint8_t b = colorBgra[i + 0];
            const uint8_t g = colorBgra[i + 1];
            const uint8_t r = colorBgra[i + 2];
            uint8_t a = 255;
            if (hasAlpha) {
                a = colorBgra[i + 3];
            } else if (!maskBgra.empty()) {
                a = (maskBgra[i + 0] == 0 && maskBgra[i + 1] == 0 && maskBgra[i + 2] == 0) ? 255 : 0;
            }
            out.rgba[i + 0] = r;
            out.rgba[i + 1] = g;
            out.rgba[i + 2] = b;
            out.rgba[i + 3] = a;
            if (a > 8) {
                if (x < minX) minX = x;
                if (y < minY) minY = y;
                if (x > maxX) maxX = x;
                if (y > maxY) maxY = y;
            }
        }
    }

    // SHIL_JUMBO (256x256) puts legacy 48x48 icons in the top-left corner surrounded by empty transparency.
    // Crop tightly to the visible icon box when it occupies less than half of each axis so it renders centered.
    if (maxX >= minX && maxY >= minY) {
        const int cw = maxX - minX + 1;
        const int ch = maxY - minY + 1;
        if (cw < w / 2 && ch < h / 2 && cw >= 16 && ch >= 16) {
            const int side = std::max(cw, ch);
            const int x0 = std::clamp(minX - (side - cw) / 2, 0, w - side);
            const int y0 = std::clamp(minY - (side - ch) / 2, 0, h - side);
            std::vector<uint8_t> cropped(static_cast<size_t>(side) * static_cast<size_t>(side) * 4u, 0);
            for (int y = 0; y < side; y++) {
                std::memcpy(
                        cropped.data() + static_cast<size_t>(y) * static_cast<size_t>(side) * 4u,
                        out.rgba.data() + (static_cast<size_t>(y0 + y) * static_cast<size_t>(w) + static_cast<size_t>(x0)) * 4u,
                        static_cast<size_t>(side) * 4u);
            }
            out.width = side;
            out.height = side;
            out.rgba = std::move(cropped);
        }
    }
    return out;
}

// Persistent COM STA worker for Shell thumbnail extraction with hung-extension detection & recovery.
// Many Shell extensions (D2D/SVG/EPS/AI/PDF/video codecs) crash with heap corruption in ntdll.dll
// when called concurrently from multiple threads, so requests normally run one at a time on a single
// STA thread. If a Shell extension hangs past timeoutMs, the hung STA thread is retired and a fresh
// replacement STA thread is spawned immediately so queued items (videos, other files) keep moving.
class ShellThumbStaWorker {
public:
    static constexpr int kMaxHungWorkers = 6;

    static ShellThumbStaWorker& instance() {
        // Intentionally leaked on process exit so shutdown never deadlocks waiting on COM/loader lock.
        static auto* inst = new ShellThumbStaWorker();
        return *inst;
    }

    ShellThumbResult extract(
            const std::wstring& fullPath,
            const int maxDim,
            const ShellThumbMode mode,
            const int timeoutMs,
            const std::function<bool()>& isCancelled) {
        ShellThumbResult out;
        auto req = std::make_shared<Request>();
        req->fullPath = fullPath;
        req->maxDim = maxDim;
        req->mode = mode;
        req->isCancelled = isCancelled;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (activeWorker_ == nullptr || activeWorker_->retired.load(std::memory_order_acquire)) {
                spawnWorkerLocked();
            }
            queue_.push_back(req);
        }
        cv_.notify_one();

        const int clampedTimeoutMs = std::clamp(timeoutMs, 200, 30000);
        const auto queueWaitLimit = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::max(clampedTimeoutMs * 3, 6000));

        std::unique_lock<std::mutex> rlock(req->mutex);
        // Phase 1: wait for the STA thread to dequeue and start this request.
        while (!req->started && !req->done) {
            if (isCancelled && isCancelled()) {
                req->abandoned = true;
                return out;
            }
            if (std::chrono::steady_clock::now() >= queueWaitLimit) {
                req->abandoned = true;
                out.timedOut = true;
                return out;
            }
            req->cv.wait_for(rlock, std::chrono::milliseconds(50));
        }

        // Phase 2: execution has started on the STA thread; enforce timeoutMs on the Shell call itself.
        const auto execDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(clampedTimeoutMs);
        while (!req->done) {
            if (isCancelled && isCancelled()) {
                // Caller no longer needs the result; don't retire a healthy worker unless it actually hangs.
                req->abandoned = true;
                return out;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= execDeadline) {
                req->abandoned = true;
                rlock.unlock();
                retireIfStillRunning(req);
                out.timedOut = true;
                return out;
            }
            const auto remaining = execDeadline - now;
            const auto step = std::min(
                    remaining,
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(50)));
            req->cv.wait_for(rlock, step);
        }

        out.bitmap = std::move(req->result);
        return out;
    }

private:
    struct Request {
        std::wstring fullPath;
        int maxDim = 0;
        ShellThumbMode mode = ShellThumbMode::Default;
        std::function<bool()> isCancelled;
        std::mutex mutex;
        std::condition_variable cv;
        bool started = false;
        bool done = false;
        bool abandoned = false;
        RgbaBitmap result;
    };

    struct StaWorkerState {
        std::atomic<bool> retired{false};
        std::shared_ptr<Request> currentReq;  // guarded by ShellThumbStaWorker::mutex_
    };

    ShellThumbStaWorker() {
        const std::lock_guard<std::mutex> lock(mutex_);
        spawnWorkerLocked();
    }

    void spawnWorkerLocked() {
        auto state = std::make_shared<StaWorkerState>();
        activeWorker_ = state;
        std::thread([this, state]() { runLoop(state); }).detach();
    }

    void retireIfStillRunning(const std::shared_ptr<Request>& hungReq) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (activeWorker_ != nullptr &&
                !activeWorker_->retired.load(std::memory_order_acquire) &&
                activeWorker_->currentReq == hungReq) {
                activeWorker_->retired.store(true, std::memory_order_release);
                const int hungCount = hungWorkerCount_.fetch_add(1, std::memory_order_acq_rel) + 1;
                if (hungCount <= kMaxHungWorkers) {
                    spawnWorkerLocked();
                } else {
                    activeWorker_.reset();
                }
            }
        }
        cv_.notify_all();
    }

    void runLoop(std::shared_ptr<StaWorkerState> state) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        for (;;) {
            std::shared_ptr<Request> req;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&]() {
                    return state->retired.load(std::memory_order_acquire) || !queue_.empty();
                });
                if (state->retired.load(std::memory_order_acquire)) {
                    state->currentReq.reset();
                    break;
                }
                req = std::move(queue_.front());
                queue_.pop_front();
                state->currentReq = req;
            }

            bool skip = false;
            {
                const std::lock_guard<std::mutex> rlock(req->mutex);
                if (req->abandoned || (req->isCancelled && req->isCancelled())) {
                    req->done = true;
                    skip = true;
                } else {
                    req->started = true;
                }
            }
            req->cv.notify_one();

            if (!skip) {
                RgbaBitmap bmp;
                try {
                    HBITMAP hbm = nullptr;
                    bool isThumb = false;
                    if (extractShellHbitmapSeh(
                            req->fullPath.c_str(), req->maxDim, req->mode, &hbm, &isThumb) &&
                        hbm != nullptr) {
                        bmp = hbitmapToRgba(hbm);
                        bmp.isThumbnail = isThumb && !bmp.rgba.empty();
                        DeleteObject(hbm);
                    }
                } catch (...) {
                    bmp = {};
                }

                {
                    const std::lock_guard<std::mutex> rlock(req->mutex);
                    if (!req->abandoned) {
                        req->result = std::move(bmp);
                    }
                    req->done = true;
                }
                req->cv.notify_one();
            }

            {
                const std::lock_guard<std::mutex> lock(mutex_);
                state->currentReq.reset();
            }
            if (state->retired.load(std::memory_order_acquire)) {
                hungWorkerCount_.fetch_sub(1, std::memory_order_acq_rel);
                break;
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Request>> queue_;
    std::shared_ptr<StaWorkerState> activeWorker_;
    std::atomic<int> hungWorkerCount_{0};
};

// Lightweight WinRT async completion waiter (agile, ref-counted so caller timeouts/cancellations are safe).
struct WinRtAsyncWaitState {
    std::mutex mutex;
    std::condition_variable cv;
    bool completed = false;
    ABI::Windows::Foundation::AsyncStatus status = ABI::Windows::Foundation::AsyncStatus::Started;
};

template <typename HandlerInterface, typename AsyncPtr>
class WinRtCompletedHandler final : public HandlerInterface, public IAgileObject {
public:
    explicit WinRtCompletedHandler(std::shared_ptr<WinRtAsyncWaitState> state)
        : state_(std::move(state)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(HandlerInterface)) {
            *ppvObject = static_cast<HandlerInterface*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == __uuidof(IAgileObject)) {
            *ppvObject = static_cast<IAgileObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (next == 0) delete this;
        return next;
    }

    HRESULT STDMETHODCALLTYPE Invoke(AsyncPtr*, ABI::Windows::Foundation::AsyncStatus status) override {
        {
            const std::lock_guard<std::mutex> lock(state_->mutex);
            state_->status = status;
            state_->completed = true;
        }
        state_->cv.notify_all();
        return S_OK;
    }

private:
    std::atomic<ULONG> refCount_{1};
    std::shared_ptr<WinRtAsyncWaitState> state_;
};

template <typename AsyncInterface>
bool waitForWinRtAsync(
        AsyncInterface* asyncObj,
        const std::shared_ptr<WinRtAsyncWaitState>& state,
        const std::chrono::steady_clock::time_point deadline,
        const std::function<bool()>& isCancelled) {
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->completed) {
        if ((isCancelled && isCancelled()) || std::chrono::steady_clock::now() >= deadline) {
            lock.unlock();
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncInfo> info;
            if (SUCCEEDED(asyncObj->QueryInterface(IID_PPV_ARGS(&info))) && info) {
                info->Cancel();
            }
            return false;
        }
        const auto remaining = deadline - std::chrono::steady_clock::now();
        const auto step = std::min(
                remaining,
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(50)));
        state->cv.wait_for(lock, step);
    }
    return state->status == ABI::Windows::Foundation::AsyncStatus::Completed;
}

struct WinRtPdfApi {
    using FnRoInitialize = HRESULT(WINAPI*)(RO_INIT_TYPE);
    using FnRoUninitialize = void(WINAPI*)();
    using FnRoGetActivationFactory = HRESULT(WINAPI*)(HSTRING, REFIID, void**);
    using FnRoActivateInstance = HRESULT(WINAPI*)(HSTRING, IInspectable**);
    using FnWindowsCreateString = HRESULT(WINAPI*)(PCNZWCH, UINT32, HSTRING*);
    using FnWindowsDeleteString = HRESULT(WINAPI*)(HSTRING);
    using FnCreateRasOverStream = HRESULT(WINAPI*)(IStream*, BSOS_OPTIONS, REFIID, void**);
    using FnCreateStreamOverRas = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);

    FnRoInitialize roInitialize = nullptr;
    FnRoUninitialize roUninitialize = nullptr;
    FnRoGetActivationFactory roGetActivationFactory = nullptr;
    FnRoActivateInstance roActivateInstance = nullptr;
    FnWindowsCreateString windowsCreateString = nullptr;
    FnWindowsDeleteString windowsDeleteString = nullptr;
    FnCreateRasOverStream createRasOverStream = nullptr;
    FnCreateStreamOverRas createStreamOverRas = nullptr;
    bool available = false;

    static const WinRtPdfApi& get() {
        static WinRtPdfApi api = []() {
            WinRtPdfApi a;
            HMODULE combase = LoadLibraryW(L"combase.dll");
            HMODULE shcore = LoadLibraryW(L"shcore.dll");
            if (combase != nullptr && shcore != nullptr) {
                a.roInitialize = reinterpret_cast<FnRoInitialize>(GetProcAddress(combase, "RoInitialize"));
                a.roUninitialize = reinterpret_cast<FnRoUninitialize>(GetProcAddress(combase, "RoUninitialize"));
                a.roGetActivationFactory =
                        reinterpret_cast<FnRoGetActivationFactory>(GetProcAddress(combase, "RoGetActivationFactory"));
                a.roActivateInstance =
                        reinterpret_cast<FnRoActivateInstance>(GetProcAddress(combase, "RoActivateInstance"));
                a.windowsCreateString =
                        reinterpret_cast<FnWindowsCreateString>(GetProcAddress(combase, "WindowsCreateString"));
                a.windowsDeleteString =
                        reinterpret_cast<FnWindowsDeleteString>(GetProcAddress(combase, "WindowsDeleteString"));
                a.createRasOverStream = reinterpret_cast<FnCreateRasOverStream>(
                        GetProcAddress(shcore, "CreateRandomAccessStreamOverStream"));
                a.createStreamOverRas = reinterpret_cast<FnCreateStreamOverRas>(
                        GetProcAddress(shcore, "CreateStreamOverRandomAccessStream"));
                a.available = a.roInitialize && a.roUninitialize && a.roGetActivationFactory &&
                              a.roActivateInstance && a.windowsCreateString && a.windowsDeleteString &&
                              a.createRasOverStream && a.createStreamOverRas;
            }
            return a;
        }();
        return api;
    }
};

class ScopedHString {
public:
    ScopedHString(const WinRtPdfApi& api, const wchar_t* str) : api_(api) {
        if (str != nullptr && api_.windowsCreateString != nullptr) {
            api_.windowsCreateString(str, static_cast<UINT32>(std::wcslen(str)), &hstr_);
        }
    }
    ~ScopedHString() {
        if (hstr_ != nullptr && api_.windowsDeleteString != nullptr) {
            api_.windowsDeleteString(hstr_);
        }
    }
    ScopedHString(const ScopedHString&) = delete;
    ScopedHString& operator=(const ScopedHString&) = delete;
    HSTRING get() const { return hstr_; }

private:
    const WinRtPdfApi& api_;
    HSTRING hstr_ = nullptr;
};

std::filesystem::path fastFullPath(const std::filesystem::path& p) {
    if (p.empty()) return {};
    if (p.is_absolute()) return p.lexically_normal();
    return resolveFullPath(p);
}

std::wstring findFfmpegExecutable() {
    static std::once_flag once;
    static std::wstring cached;
    std::call_once(once, []() {
        wchar_t buf[32768] = {};
        const DWORD len = SearchPathW(nullptr, L"ffmpeg.exe", nullptr,
                static_cast<DWORD>(std::size(buf)), buf, nullptr);
        if (len > 0 && len < std::size(buf)) {
            cached.assign(buf, len);
        }
    });
    return cached;
}

bool runFfmpegSingleFrame(
        const std::wstring& ffmpegExe,
        const std::wstring& videoPath,
        const std::wstring& outPngPath,
        const wchar_t* seekArg,
        const int maxDim) {
    const int dim = std::clamp(maxDim, 64, 1024);
    std::wstring cmd;
    cmd.reserve(ffmpegExe.size() + videoPath.size() + outPngPath.size() + 256);
    cmd += L"\"";
    cmd += ffmpegExe;
    cmd += L"\" -hide_banner -loglevel quiet -nostdin -y -ss ";
    cmd += seekArg;
    cmd += L" -i \"";
    cmd += videoPath;
    cmd += L"\" -frames:v 1 -vf \"scale='min(";
    cmd += std::to_wstring(dim);
    cmd += L",iw)':'min(";
    cmd += std::to_wstring(dim);
    cmd += L",ih)':force_original_aspect_ratio=decrease\" -f image2 \"";
    cmd += outPngPath;
    cmd += L"\"";

    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(
            ffmpegExe.c_str(),
            cmdBuf.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
            nullptr,
            nullptr,
            &si,
            &pi)) {
        return false;
    }

    const DWORD waitRes = WaitForSingleObject(pi.hProcess, 6000);
    DWORD exitCode = 1;
    if (waitRes == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    } else {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 500);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exitCode != 0) return false;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(std::filesystem::path(outPngPath), ec);
    return !ec && sz > 0;
}

}  // namespace

ShellThumbResult extractFileThumbnailRgbaEx(
        const std::filesystem::path& filePath,
        const int maxDim,
        const ShellThumbMode mode,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    try {
        if (filePath.empty() || maxDim <= 0) return {};
        const std::filesystem::path full = fastFullPath(filePath);
        if (full.empty()) return {};
        return ShellThumbStaWorker::instance().extract(full.wstring(), maxDim, mode, timeoutMs, isCancelled);
    } catch (...) {
        return {};
    }
}

RgbaBitmap extractFileThumbnailRgba(
        const std::filesystem::path& filePath, const int maxDim, const bool preferThumbnailOnly) {
    return extractFileThumbnailRgbaEx(
                   filePath,
                   maxDim,
                   preferThumbnailOnly ? ShellThumbMode::PreferThumbnail : ShellThumbMode::Default)
            .bitmap;
}

RgbaBitmap extractFileTypeIconRgba(
        const std::filesystem::path& filePath, const bool isDirectory, const int maxDim) {
    try {
        if (maxDim <= 0) return {};
        std::wstring queryName = isDirectory ? L"folder" : filePath.extension().wstring();
        if (queryName.empty()) queryName = L"file";

        SHFILEINFOW sfi{};
        const DWORD attrs = isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (SHGetFileInfoW(
                queryName.c_str(),
                attrs,
                &sfi,
                sizeof(sfi),
                SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) == 0) {
            return {};
        }

        HICON hIcon = nullptr;
        const int listOrder[2] = {SHIL_JUMBO, SHIL_EXTRALARGE};
        for (const int listId : listOrder) {
            Microsoft::WRL::ComPtr<IImageList> iml;
            if (SUCCEEDED(SHGetImageList(listId, IID_PPV_ARGS(&iml))) && iml) {
                if (SUCCEEDED(iml->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &hIcon)) && hIcon != nullptr) {
                    break;
                }
            }
        }
        if (hIcon == nullptr) {
            SHFILEINFOW iconInfo{};
            if (SHGetFileInfoW(
                    queryName.c_str(),
                    attrs,
                    &iconInfo,
                    sizeof(iconInfo),
                    SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_LARGEICON) != 0) {
                hIcon = iconInfo.hIcon;
            }
        }
        if (hIcon == nullptr) return {};

        RgbaBitmap bmp = hiconToRgba(hIcon);
        DestroyIcon(hIcon);
        bmp.isThumbnail = false;
        return bmp;
    } catch (...) {
        return {};
    }
}

RgbaBitmap renderPdfFirstPageRgba(
        const std::filesystem::path& pdfPath,
        const int maxDim,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    RgbaBitmap out;
    try {
        if (pdfPath.empty() || maxDim <= 0) return out;
        if (isCancelled && isCancelled()) return out;

        const WinRtPdfApi& api = WinRtPdfApi::get();
        if (!api.available) return out;

        const std::filesystem::path full = fastFullPath(pdfPath);
        if (full.empty()) return out;

        const DWORD attrs = GetFileAttributesW(full.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return out;
        }
        if ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0) {
            return out;
        }

        const HRESULT roHr = api.roInitialize(RO_INIT_MULTITHREADED);
        const bool shouldUninit = (roHr == S_OK || roHr == S_FALSE);
        struct RoGuard {
            const WinRtPdfApi& apiRef;
            bool uninit = false;
            ~RoGuard() {
                if (uninit) apiRef.roUninitialize();
            }
        } roGuard{api, shouldUninit};

        if (FAILED(roHr) && roHr != RPC_E_CHANGED_MODE) {
            return out;
        }

        const auto deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 1000, 60000));

        Microsoft::WRL::ComPtr<IStream> fileStream;
        if (FAILED(SHCreateStreamOnFileEx(
                full.c_str(),
                STGM_READ | STGM_SHARE_DENY_NONE,
                FILE_ATTRIBUTE_NORMAL,
                FALSE,
                nullptr,
                &fileStream)) ||
            !fileStream) {
            return out;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Storage::Streams::IRandomAccessStream> inputRas;
        if (FAILED(api.createRasOverStream(
                fileStream.Get(), BSOS_DEFAULT, IID_PPV_ARGS(&inputRas))) ||
            !inputRas) {
            return out;
        }

        ScopedHString pdfDocClass(api, RuntimeClass_Windows_Data_Pdf_PdfDocument);
        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfDocumentStatics> pdfStatics;
        if (FAILED(api.roGetActivationFactory(pdfDocClass.get(), IID_PPV_ARGS(&pdfStatics))) || !pdfStatics) {
            return out;
        }

        using LoadOp = ABI::Windows::Foundation::IAsyncOperation<ABI::Windows::Data::Pdf::PdfDocument*>;
        using LoadHandler = WinRtCompletedHandler<
                ABI::Windows::Foundation::IAsyncOperationCompletedHandler<ABI::Windows::Data::Pdf::PdfDocument*>,
                LoadOp>;

        Microsoft::WRL::ComPtr<LoadOp> loadOp;
        if (FAILED(pdfStatics->LoadFromStreamAsync(inputRas.Get(), &loadOp)) || !loadOp) {
            return out;
        }

        auto loadState = std::make_shared<WinRtAsyncWaitState>();
        Microsoft::WRL::ComPtr<LoadHandler> loadHandler;
        loadHandler.Attach(new LoadHandler(loadState));
        if (FAILED(loadOp->put_Completed(loadHandler.Get()))) {
            return out;
        }
        if (!waitForWinRtAsync(loadOp.Get(), loadState, deadline, isCancelled)) {
            return out;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfDocument> pdfDoc;
        if (FAILED(loadOp->GetResults(&pdfDoc)) || !pdfDoc) {
            return out;
        }

        UINT32 pageCount = 0;
        if (FAILED(pdfDoc->get_PageCount(&pageCount)) || pageCount == 0) {
            return out;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfPage> page;
        if (FAILED(pdfDoc->GetPage(0, &page)) || !page) {
            return out;
        }

        auto closeClosable = [](IUnknown* obj) {
            if (obj == nullptr) return;
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> closable;
            if (SUCCEEDED(obj->QueryInterface(IID_PPV_ARGS(&closable))) && closable) {
                closable->Close();
            }
        };

        ABI::Windows::Foundation::Size pageSize{};
        if (FAILED(page->get_Size(&pageSize)) || pageSize.Width <= 0.0f || pageSize.Height <= 0.0f) {
            closeClosable(page.Get());
            return out;
        }

        const double scale = std::min(
                static_cast<double>(maxDim) / static_cast<double>(pageSize.Width),
                static_cast<double>(maxDim) / static_cast<double>(pageSize.Height));
        const int dstW = std::clamp(static_cast<int>(std::lround(pageSize.Width * scale)), 1, maxDim);
        const int dstH = std::clamp(static_cast<int>(std::lround(pageSize.Height * scale)), 1, maxDim);

        ScopedHString optionsClass(api, RuntimeClass_Windows_Data_Pdf_PdfPageRenderOptions);
        Microsoft::WRL::ComPtr<IInspectable> optionsInsp;
        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfPageRenderOptions> options;
        if (FAILED(api.roActivateInstance(optionsClass.get(), &optionsInsp)) ||
            !optionsInsp ||
            FAILED(optionsInsp.As(&options)) ||
            !options) {
            closeClosable(page.Get());
            return out;
        }

        options->put_DestinationWidth(static_cast<UINT32>(dstW));
        options->put_DestinationHeight(static_cast<UINT32>(dstH));
        ABI::Windows::UI::Color white{255, 255, 255, 255};
        options->put_BackgroundColor(white);

        ScopedHString memStreamClass(api, RuntimeClass_Windows_Storage_Streams_InMemoryRandomAccessStream);
        Microsoft::WRL::ComPtr<IInspectable> memInsp;
        Microsoft::WRL::ComPtr<ABI::Windows::Storage::Streams::IRandomAccessStream> outRas;
        if (FAILED(api.roActivateInstance(memStreamClass.get(), &memInsp)) ||
            !memInsp ||
            FAILED(memInsp.As(&outRas)) ||
            !outRas) {
            closeClosable(page.Get());
            return out;
        }

        using RenderAction = ABI::Windows::Foundation::IAsyncAction;
        using RenderHandler = WinRtCompletedHandler<
                ABI::Windows::Foundation::IAsyncActionCompletedHandler,
                RenderAction>;

        Microsoft::WRL::ComPtr<RenderAction> renderAction;
        if (FAILED(page->RenderWithOptionsToStreamAsync(outRas.Get(), options.Get(), &renderAction)) ||
            !renderAction) {
            closeClosable(outRas.Get());
            closeClosable(page.Get());
            return out;
        }

        auto renderState = std::make_shared<WinRtAsyncWaitState>();
        Microsoft::WRL::ComPtr<RenderHandler> renderHandler;
        renderHandler.Attach(new RenderHandler(renderState));
        if (FAILED(renderAction->put_Completed(renderHandler.Get())) ||
            !waitForWinRtAsync(renderAction.Get(), renderState, deadline, isCancelled)) {
            closeClosable(outRas.Get());
            closeClosable(page.Get());
            return out;
        }

        Microsoft::WRL::ComPtr<IStream> outStream;
        if (SUCCEEDED(api.createStreamOverRas(outRas.Get(), IID_PPV_ARGS(&outStream))) && outStream) {
            LARGE_INTEGER zero{};
            if (SUCCEEDED(outStream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
                std::vector<uint8_t> pngBytes;
                uint8_t chunk[16384];
                constexpr size_t kMaxPngBytes = 16u * 1024u * 1024u;
                for (;;) {
                    ULONG bytesRead = 0;
                    const HRESULT rhr = outStream->Read(chunk, sizeof(chunk), &bytesRead);
                    if (FAILED(rhr) || bytesRead == 0) break;
                    if (pngBytes.size() + bytesRead > kMaxPngBytes) {
                        pngBytes.clear();
                        break;
                    }
                    pngBytes.insert(pngBytes.end(), chunk, chunk + bytesRead);
                }
                if (!pngBytes.empty()) {
                    LoadedImage decoded = decodeImageMemory(pngBytes.data(), pngBytes.size());
                    if (decoded.pixels != nullptr && decoded.width > 0 && decoded.height > 0) {
                        out.width = decoded.width;
                        out.height = decoded.height;
                        const size_t bytes =
                                static_cast<size_t>(decoded.width) * static_cast<size_t>(decoded.height) * 4u;
                        out.rgba.resize(bytes);
                        std::memcpy(out.rgba.data(), decoded.pixels, bytes);
                        out.isThumbnail = true;
                    }
                }
            }
        }

        closeClosable(outRas.Get());
        closeClosable(page.Get());
        closeClosable(inputRas.Get());
        return out;
    } catch (...) {
        return {};
    }
}

bool extractVideoThumbnailPng(
        const std::filesystem::path& videoPath, const std::filesystem::path& outPngPath, const int maxDim) {
    try {
        if (videoPath.empty() || outPngPath.empty() || maxDim <= 0) return false;
        const std::wstring ffmpegExe = findFfmpegExecutable();
        if (ffmpegExe.empty()) return false;

        const std::filesystem::path fullVideo = fastFullPath(videoPath);
        if (fullVideo.empty()) return false;

        std::error_code ec;
        std::filesystem::create_directories(outPngPath.parent_path(), ec);
        if (ec) return false;

        static std::atomic<uint64_t> tmpSeq{1};
        const uint64_t seq = tmpSeq.fetch_add(1, std::memory_order_relaxed);
        const std::filesystem::path tmpPng =
                outPngPath.parent_path() / (outPngPath.filename().wstring() + L"." + std::to_wstring(seq) + L".tmp.png");

        bool ok = runFfmpegSingleFrame(ffmpegExe, fullVideo.wstring(), tmpPng.wstring(), L"00:00:01.0", maxDim);
        if (!ok) {
            std::error_code rmEc;
            std::filesystem::remove(tmpPng, rmEc);
            ok = runFfmpegSingleFrame(ffmpegExe, fullVideo.wstring(), tmpPng.wstring(), L"00:00:00.0", maxDim);
        }
        if (!ok) {
            std::error_code rmEc;
            std::filesystem::remove(tmpPng, rmEc);
            return false;
        }
        if (!replaceFileAtomic(tmpPng, outPngPath)) {
            std::error_code rmEc;
            std::filesystem::remove(tmpPng, rmEc);
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

AudioPcmData extractAudioPcm(
        const std::filesystem::path& audioPath,
        const double maxSeconds,
        const int targetSampleRate,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    AudioPcmData out;
    try {
        if (audioPath.empty() || maxSeconds <= 0.0 || targetSampleRate < 8000) return out;
        if (isCancelled && isCancelled()) return out;

        const std::wstring ffmpegExe = findFfmpegExecutable();
        if (ffmpegExe.empty()) return out;

        const std::filesystem::path fullAudio = fastFullPath(audioPath);
        if (fullAudio.empty()) return out;

        const DWORD attrs = GetFileAttributesW(fullAudio.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return out;
        if ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0) return out;

        const int sr = std::clamp(targetSampleRate, 8000, 48000);
        const double clampedSec = std::clamp(maxSeconds, 1.0, 20.0);
        const size_t maxBytes =
                static_cast<size_t>(std::ceil(clampedSec * static_cast<double>(sr))) * 2u * sizeof(float) + 65536u;

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE stdoutRead = nullptr;
        HANDLE stdoutWrite = nullptr;
        if (!CreatePipe(&stdoutRead, &stdoutWrite, &sa, 0)) {
            return out;
        }
        SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);

        HANDLE nulHandle = CreateFileW(
                L"NUL",
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                &sa,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);

        wchar_t durBuf[32];
        std::swprintf(durBuf, std::size(durBuf), L"%.2f", clampedSec);

        std::wstring cmd;
        cmd.reserve(ffmpegExe.size() + fullAudio.wstring().size() + 256);
        cmd += L"\"";
        cmd += ffmpegExe;
        cmd += L"\" -hide_banner -loglevel quiet -nostdin -vn -sn -dn -i \"";
        cmd += fullAudio.wstring();
        cmd += L"\" -t ";
        cmd += durBuf;
        cmd += L" -ar ";
        cmd += std::to_wstring(sr);
        cmd += L" -ac 2 -f f32le pipe:1";

        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = (nulHandle != INVALID_HANDLE_VALUE) ? nulHandle : nullptr;
        si.hStdError = (nulHandle != INVALID_HANDLE_VALUE) ? nulHandle : nullptr;
        si.hStdOutput = stdoutWrite;

        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(
                ffmpegExe.c_str(),
                cmdBuf.data(),
                nullptr,
                nullptr,
                TRUE,
                CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                nullptr,
                nullptr,
                &si,
                &pi);

        CloseHandle(stdoutWrite);
        if (nulHandle != INVALID_HANDLE_VALUE) {
            CloseHandle(nulHandle);
        }
        if (!ok) {
            CloseHandle(stdoutRead);
            return out;
        }

        const auto deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 500, 30000));
        std::vector<uint8_t> rawBytes;
        rawBytes.reserve(std::min<size_t>(maxBytes, 2u * 1024u * 1024u));
        uint8_t chunk[32768];
        bool aborted = false;

        auto drainAvailable = [&]() -> bool {
            for (;;) {
                DWORD avail = 0;
                if (!PeekNamedPipe(stdoutRead, nullptr, 0, nullptr, &avail, nullptr)) {
                    return false;  // Pipe closed / EOF
                }
                if (avail == 0) return true;
                const DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
                DWORD nRead = 0;
                if (!ReadFile(stdoutRead, chunk, toRead, &nRead, nullptr) || nRead == 0) {
                    return false;
                }
                const size_t remain = (rawBytes.size() < maxBytes) ? (maxBytes - rawBytes.size()) : 0u;
                const size_t take = std::min<size_t>(nRead, remain);
                if (take > 0) {
                    rawBytes.insert(rawBytes.end(), chunk, chunk + take);
                }
                if (rawBytes.size() >= maxBytes) {
                    return false;
                }
            }
        };

        for (;;) {
            if (!drainAvailable()) break;
            if ((isCancelled && isCancelled()) || std::chrono::steady_clock::now() >= deadline) {
                aborted = true;
                break;
            }
            const DWORD waitRes = WaitForSingleObject(pi.hProcess, 15);
            if (waitRes == WAIT_OBJECT_0) {
                drainAvailable();
                break;
            }
        }

        if (aborted) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 300);
        }
        CloseHandle(stdoutRead);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        if (aborted || rawBytes.size() < 2u * sizeof(float) * 64u) {
            return out;
        }

        const size_t frameCount = rawBytes.size() / (2u * sizeof(float));
        std::vector<float> stereo(frameCount * 2u);
        std::memcpy(stereo.data(), rawBytes.data(), frameCount * 2u * sizeof(float));

        // Detect mono tracks (ffmpeg duplicates mono into identical L/R with -ac 2).
        bool isMono = true;
        const size_t checkStep = std::max<size_t>(1u, frameCount / 2048u);
        for (size_t i = 0; i < frameCount; i += checkStep) {
            if (std::abs(stereo[i * 2u] - stereo[i * 2u + 1u]) > 1e-4f) {
                isMono = false;
                break;
            }
        }

        out.sampleRate = sr;
        if (isMono) {
            out.channels = 1;
            out.samples.resize(frameCount);
            for (size_t i = 0; i < frameCount; i++) {
                out.samples[i] = stereo[i * 2u];
            }
        } else {
            out.channels = 2;
            out.samples = std::move(stereo);
        }
        return out;
    } catch (...) {
        return {};
    }
}

struct VideoPreviewStream::Impl {
    std::mutex procMutex;
    HANDLE procHandle = nullptr;
    HANDLE jobHandle = nullptr;

    std::mutex paceMutex;
    std::condition_variable paceCv;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> running{false};

    std::mutex frameMutex;
    std::vector<uint8_t> latestFrame;
    int frameW = 0;
    int frameH = 0;
    bool hasNewFrame = false;

    std::thread worker;

    void stop() {
        stopRequested.store(true, std::memory_order_release);
        paceCv.notify_all();
        {
            const std::lock_guard<std::mutex> lock(procMutex);
            if (procHandle != nullptr) {
                TerminateProcess(procHandle, 0);
            }
        }
        if (worker.joinable()) {
            worker.join();
        }
        {
            const std::lock_guard<std::mutex> lock(procMutex);
            if (procHandle != nullptr) {
                WaitForSingleObject(procHandle, 300);
                CloseHandle(procHandle);
                procHandle = nullptr;
            }
            if (jobHandle != nullptr) {
                CloseHandle(jobHandle);
                jobHandle = nullptr;
            }
        }
        {
            const std::lock_guard<std::mutex> lock(frameMutex);
            latestFrame.clear();
            latestFrame.shrink_to_fit();
            frameW = 0;
            frameH = 0;
            hasNewFrame = false;
        }
        running.store(false, std::memory_order_release);
    }

    ~Impl() {
        stop();
    }
};

VideoPreviewStream::VideoPreviewStream() : impl_(std::make_unique<Impl>()) {}
VideoPreviewStream::~VideoPreviewStream() = default;

bool VideoPreviewStream::start(
        const std::filesystem::path& videoPath, const int frameWidth, const int frameHeight, const int fps) {
    try {
        stop();
        if (videoPath.empty() || frameWidth < 16 || frameHeight < 16) return false;
        const std::wstring ffmpegExe = findFfmpegExecutable();
        if (ffmpegExe.empty()) return false;

        const std::filesystem::path fullVideo = fastFullPath(videoPath);
        if (fullVideo.empty()) return false;

        const int w = std::clamp(frameWidth & ~1, 16, 512);
        const int h = std::clamp(frameHeight & ~1, 16, 512);
        const int targetFps = std::clamp(fps, 5, 30);

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE stdoutRead = nullptr;
        HANDLE stdoutWrite = nullptr;
        if (!CreatePipe(&stdoutRead, &stdoutWrite, &sa, 0)) {
            return false;
        }
        SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);

        HANDLE nulHandle = CreateFileW(
                L"NUL",
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                &sa,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);

        std::wstring cmd;
        cmd.reserve(ffmpegExe.size() + fullVideo.wstring().size() + 320);
        cmd += L"\"";
        cmd += ffmpegExe;
        cmd += L"\" -hide_banner -loglevel quiet -nostdin -an -sn -dn -stream_loop -1 -i \"";
        cmd += fullVideo.wstring();
        cmd += L"\" -vf \"fps=";
        cmd += std::to_wstring(targetFps);
        cmd += L",scale=";
        cmd += std::to_wstring(w);
        cmd += L":";
        cmd += std::to_wstring(h);
        cmd += L":force_original_aspect_ratio=decrease:flags=area,pad=";
        cmd += std::to_wstring(w);
        cmd += L":";
        cmd += std::to_wstring(h);
        cmd += L":(ow-iw)/2:(oh-ih)/2:color=black\" -pix_fmt rgba -f rawvideo pipe:1";

        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = (nulHandle != INVALID_HANDLE_VALUE) ? nulHandle : nullptr;
        si.hStdError = (nulHandle != INVALID_HANDLE_VALUE) ? nulHandle : nullptr;
        si.hStdOutput = stdoutWrite;

        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(
                ffmpegExe.c_str(),
                cmdBuf.data(),
                nullptr,
                nullptr,
                TRUE,
                CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED,
                nullptr,
                nullptr,
                &si,
                &pi);

        CloseHandle(stdoutWrite);
        if (nulHandle != INVALID_HANDLE_VALUE) {
            CloseHandle(nulHandle);
        }
        if (!ok) {
            CloseHandle(stdoutRead);
            return false;
        }

        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
            AssignProcessToJobObject(job, pi.hProcess);
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        {
            const std::lock_guard<std::mutex> lock(impl_->procMutex);
            impl_->procHandle = pi.hProcess;
            impl_->jobHandle = job;
        }
        impl_->stopRequested.store(false, std::memory_order_release);
        impl_->running.store(true, std::memory_order_release);

        Impl* implPtr = impl_.get();
        impl_->worker = std::thread([implPtr, stdoutRead, w, h, targetFps]() {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            const size_t frameBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
            std::vector<uint8_t> buf(frameBytes);
            const auto frameInterval = std::chrono::microseconds(1000000LL / targetFps);
            std::chrono::steady_clock::time_point streamStart{};
            uint64_t frameCount = 0;

            while (!implPtr->stopRequested.load(std::memory_order_acquire)) {
                size_t got = 0;
                bool pipeOk = true;
                while (got < frameBytes && !implPtr->stopRequested.load(std::memory_order_acquire)) {
                    const DWORD want = static_cast<DWORD>(std::min<size_t>(frameBytes - got, 1u << 20));
                    DWORD nRead = 0;
                    if (!ReadFile(stdoutRead, buf.data() + got, want, &nRead, nullptr) || nRead == 0) {
                        pipeOk = false;
                        break;
                    }
                    got += static_cast<size_t>(nRead);
                }
                if (!pipeOk || got < frameBytes || implPtr->stopRequested.load(std::memory_order_acquire)) {
                    break;
                }

                const auto now = std::chrono::steady_clock::now();
                if (frameCount == 0) {
                    streamStart = now;
                } else {
                    const auto targetTime = streamStart + frameInterval * frameCount;
                    if (now < targetTime) {
                        std::unique_lock<std::mutex> lk(implPtr->paceMutex);
                        implPtr->paceCv.wait_until(lk, targetTime, [implPtr]() {
                            return implPtr->stopRequested.load(std::memory_order_acquire);
                        });
                        if (implPtr->stopRequested.load(std::memory_order_acquire)) break;
                    } else if (now > targetTime + std::chrono::milliseconds(250)) {
                        streamStart = now - frameInterval * frameCount;
                    }
                }
                frameCount++;

                {
                    const std::lock_guard<std::mutex> lock(implPtr->frameMutex);
                    if (implPtr->latestFrame.size() != frameBytes) {
                        implPtr->latestFrame.resize(frameBytes);
                    }
                    std::memcpy(implPtr->latestFrame.data(), buf.data(), frameBytes);
                    implPtr->frameW = w;
                    implPtr->frameH = h;
                    implPtr->hasNewFrame = true;
                }
            }

            CloseHandle(stdoutRead);
            implPtr->running.store(false, std::memory_order_release);
        });
        return true;
    } catch (...) {
        stop();
        return false;
    }
}

void VideoPreviewStream::stop() {
    if (impl_) {
        impl_->stop();
    }
}

bool VideoPreviewStream::isRunning() const {
    return impl_ && impl_->running.load(std::memory_order_acquire);
}

bool VideoPreviewStream::takeLatestFrame(std::vector<uint8_t>& outRgba, int& outWidth, int& outHeight) {
    if (!impl_) return false;
    const std::lock_guard<std::mutex> lock(impl_->frameMutex);
    if (!impl_->hasNewFrame || impl_->latestFrame.empty() || impl_->frameW <= 0 || impl_->frameH <= 0) {
        return false;
    }
    outRgba.swap(impl_->latestFrame);
    outWidth = impl_->frameW;
    outHeight = impl_->frameH;
    impl_->hasNewFrame = false;
    return true;
}

RgbaBitmap extractNavNodeIconRgba(const NavNode& node, const int iconPx) {
    try {
    ScopedComSta com;
    RgbaBitmap result;
    if (iconPx <= 0) return result;

    IShellItemImageFactory* factory = nullptr;
    if (!node.opaqueId.empty()) {
        if (PIDLIST_ABSOLUTE pidl = deserializePidl(node.opaqueId)) {
            SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&factory));
            CoTaskMemFree(pidl);
        }
    }
    if (factory == nullptr && !node.fsPath.empty()) {
        SHCreateItemFromParsingName(node.fsPath.c_str(), nullptr, IID_PPV_ARGS(&factory));
    }
    if (factory == nullptr) return result;

    SIZE sz{iconPx, iconPx};
    HBITMAP hbm = nullptr;
    if (SUCCEEDED(factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm)) && hbm != nullptr) {
        result = hbitmapToRgba(hbm);
        DeleteObject(hbm);
    }
    factory->Release();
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
        PIDLIST_ABSOLUTE qaPidl = nullptr;
        if (FAILED(SHParseDisplayName(L"shell:::{f874310e-b6b7-47dc-bc84-b9e6b38f5903}", nullptr, &qaPidl, 0, nullptr)) ||
            qaPidl == nullptr) {
            SHParseDisplayName(L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}", nullptr, &qaPidl, 0, nullptr);
        }
        if (qaPidl != nullptr) {
            NavNode homeNode = makeNavNodeFromPidl(qaPidl, false, /*isHomeRoot=*/true);
            if (homeNode.label.empty()) homeNode.label = "Home";
            homeNode.hasChildren = true;
            roots.push_back(std::move(homeNode));
            CoTaskMemFree(qaPidl);
        }
    }

    // 2. Gallery (Windows 11, if available).
    {
        PIDLIST_ABSOLUTE galPidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(L"shell:::{e88865ea-0e1c-4e20-9aa6-edcd0212c87c}", nullptr, &galPidl, 0, nullptr)) &&
            galPidl != nullptr) {
            NavNode galNode = makeNavNodeFromPidl(galPidl, false, false);
            if (!galNode.label.empty()) {
                galNode.hasChildren = false;
                roots.push_back(std::move(galNode));
            }
            CoTaskMemFree(galPidl);
        }
    }

    // 3. Desktop root folder (actual filesystem Desktop).
    {
        PIDLIST_ABSOLUTE deskPidl = nullptr;
        if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_Desktop, 0, nullptr, &deskPidl)) && deskPidl != nullptr) {
            NavNode deskNode = makeNavNodeFromPidl(deskPidl, false, false);
            if (!deskNode.label.empty()) {
                roots.push_back(std::move(deskNode));
            }
            CoTaskMemFree(deskPidl);
        }
    }

    // 4. Live Windows Desktop Shell Namespace (User Profile, OneDrive/Dropbox/Google Drive,
    //    This PC, Libraries, Network, Control Panel, Linux/WSL, etc.).
    IShellFolder* desktopFolder = nullptr;
    if (SUCCEEDED(SHGetDesktopFolder(&desktopFolder)) && desktopFolder != nullptr) {
        IEnumIDList* enumerator = nullptr;
        if (SUCCEEDED(desktopFolder->EnumObjects(nullptr, SHCONTF_FOLDERS, &enumerator)) && enumerator != nullptr) {
            PITEMID_CHILD child = nullptr;
            ULONG fetched = 0;
            while (enumerator->Next(1, &child, &fetched) == S_OK && fetched == 1 && child != nullptr) {
                SFGAOF attrs = SFGAO_FOLDER | SFGAO_STREAM | SFGAO_HIDDEN;
                desktopFolder->GetAttributesOf(1, const_cast<PCUITEMID_CHILD*>(&child), &attrs);
                if ((attrs & SFGAO_FOLDER) != 0 && (attrs & SFGAO_STREAM) == 0 && (attrs & SFGAO_HIDDEN) == 0) {
                    const std::string parse = shellDisplayName(desktopFolder, child, SHGDN_FORPARSING);
                    // Skip Recycle Bin & duplicate Home/Gallery CLSIDs if already added above.
                    const bool isHomeOrGalleryOrBin =
                            parse.find("{f874310e-b6b7-47dc-bc84-b9e6b38f5903}") != std::string::npos ||
                            parse.find("{679f85cb-0220-4080-b29b-5540cc05aab6}") != std::string::npos ||
                            parse.find("{e88865ea-0e1c-4e20-9aa6-edcd0212c87c}") != std::string::npos ||
                            parse.find("{645FF040-5081-101B-9F08-00AA002F954E}") != std::string::npos;
                    if (!isHomeOrGalleryOrBin) {
                        NavNode n = makeNavNodeFromPidl(reinterpret_cast<PCIDLIST_ABSOLUTE>(child), false, false);
                        if (!n.label.empty()) {
                            // Ensure This PC, Linux, Libraries, Network always show expand chevrons.
                            if (parse.find("{20D04FE0-3AEA-1069-A2D8-08002B30309D}") != std::string::npos ||
                                parse.find("{B2B4A4D1-2754-4140-A2EB-9A76D9D7CDC6}") != std::string::npos ||
                                parse.find("{031E4825-7B94-4DC3-B131-E946B44C8DD5}") != std::string::npos ||
                                parse.find("{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}") != std::string::npos) {
                                n.hasChildren = true;
                            }
                            roots.push_back(std::move(n));
                        }
                    }
                }
                CoTaskMemFree(child);
                child = nullptr;
            }
            enumerator->Release();
        }
        desktopFolder->Release();
    }

    return roots;
}

std::vector<NavNode> loadChildNavNodes(const NavNode& parent) {
    ScopedComSta com;
    std::vector<NavNode> children;

    PIDLIST_ABSOLUTE parentPidl = nullptr;
    if (!parent.opaqueId.empty()) {
        parentPidl = deserializePidl(parent.opaqueId);
    } else if (!parent.fsPath.empty()) {
        SHParseDisplayName(parent.fsPath.c_str(), nullptr, &parentPidl, 0, nullptr);
    }
    if (parentPidl == nullptr) return children;

    IShellFolder* desktopFolder = nullptr;
    IShellFolder* targetFolder = nullptr;
    if (SUCCEEDED(SHGetDesktopFolder(&desktopFolder)) && desktopFolder != nullptr) {
        if (ILIsEmpty(parentPidl)) {
            targetFolder = desktopFolder;
            targetFolder->AddRef();
        } else {
            desktopFolder->BindToObject(parentPidl, nullptr, IID_PPV_ARGS(&targetFolder));
        }
        desktopFolder->Release();
    }

    if (targetFolder != nullptr) {
        IEnumIDList* enumerator = nullptr;
        if (SUCCEEDED(targetFolder->EnumObjects(nullptr, SHCONTF_FOLDERS, &enumerator)) && enumerator != nullptr) {
            PITEMID_CHILD child = nullptr;
            ULONG fetched = 0;
            while (enumerator->Next(1, &child, &fetched) == S_OK && fetched == 1 && child != nullptr) {
                SFGAOF attrs = SFGAO_FOLDER | SFGAO_STREAM | SFGAO_HIDDEN;
                targetFolder->GetAttributesOf(1, const_cast<PCUITEMID_CHILD*>(&child), &attrs);
                if ((attrs & SFGAO_FOLDER) != 0 && (attrs & SFGAO_STREAM) == 0 && (attrs & SFGAO_HIDDEN) == 0) {
                    PIDLIST_ABSOLUTE fullChild = ILCombine(parentPidl, child);
                    if (fullChild != nullptr) {
                        NavNode n = makeNavNodeFromPidl(fullChild, parent.isHomeRoot, false);
                        if (!n.label.empty()) {
                            children.push_back(std::move(n));
                        }
                        CoTaskMemFree(fullChild);
                    }
                }
                CoTaskMemFree(child);
                child = nullptr;
            }
            enumerator->Release();
        }
        targetFolder->Release();
    }

    CoTaskMemFree(parentPidl);
    return children;
}

bool activateVirtualNavNode(const NavNode& node) {
    ScopedComSta com;
    if (!node.opaqueId.empty()) {
        PIDLIST_ABSOLUTE pidl = deserializePidl(node.opaqueId);
        if (pidl != nullptr) {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_IDLIST;
            sei.lpVerb = L"open";
            sei.lpIDList = pidl;
            sei.nShow = SW_SHOWNORMAL;
            const BOOL ok = ShellExecuteExW(&sei);
            CoTaskMemFree(pidl);
            return ok != FALSE;
        }
    }
    if (!node.fsPath.empty()) {
        return openFileWithDefaultApp(node.fsPath);
    }
    return false;
}

std::optional<std::filesystem::path> pickFolderDialog(
        GLFWwindow* ownerWindow, const std::string& title, const std::string& okButtonLabel) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninit = SUCCEEDED(comHr);
    if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE) {
        return std::nullopt;
    }

    std::optional<std::filesystem::path> selected;
    IFileOpenDialog* dialog = nullptr;
    const HRESULT hr = CoCreateInstance(
            CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
            IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog));
    if (SUCCEEDED(hr) && dialog != nullptr) {
        DWORD options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options))) {
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        const std::wstring wTitle = utf8ToWide(title);
        const std::wstring wOk = utf8ToWide(okButtonLabel);
        if (!wTitle.empty()) dialog->SetTitle(wTitle.c_str());
        if (!wOk.empty()) dialog->SetOkButtonLabel(wOk.c_str());

        if (SUCCEEDED(dialog->Show(hwndOf(ownerWindow)))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
                PWSTR folderPath = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &folderPath)) && folderPath != nullptr) {
                    selected = std::filesystem::path(folderPath);
                    CoTaskMemFree(folderPath);
                }
                item->Release();
            }
        }
        dialog->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
    return selected;
}

namespace {

struct RenameDialogState {
    HWND editHwnd = nullptr;
    WNDPROC origEditProc = nullptr;
    bool accepted = false;
    bool done = false;
    std::wstring resultText;
};

LRESULT CALLBACK renameEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<RenameDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN && state != nullptr) {
            SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(ID_RENAME_OK, BN_CLICKED), 0);
            return 0;
        }
        if (wParam == VK_ESCAPE && state != nullptr) {
            SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(ID_RENAME_CANCEL, BN_CLICKED), 0);
            return 0;
        }
    }
    if (msg == WM_CHAR && (wParam == '\r' || wParam == 27)) {
        return 0;
    }
    if (state != nullptr && state->origEditProc != nullptr) {
        return CallWindowProcW(state->origEditProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK renameDialogProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<RenameDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_COMMAND && state != nullptr) {
        const WORD id = LOWORD(wParam);
        if (id == ID_RENAME_OK || id == IDOK) {
            if (state->editHwnd != nullptr) {
                const int len = GetWindowTextLengthW(state->editHwnd);
                std::wstring buf(static_cast<size_t>(std::max(0, len)) + 1u, L'\0');
                if (len > 0) {
                    GetWindowTextW(state->editHwnd, buf.data(), len + 1);
                    buf.resize(static_cast<size_t>(len));
                } else {
                    buf.clear();
                }
                state->resultText = std::move(buf);
            }
            state->accepted = true;
            state->done = true;
            return 0;
        }
        if (id == ID_RENAME_CANCEL || id == IDCANCEL) {
            state->accepted = false;
            state->done = true;
            return 0;
        }
    }
    if (msg == WM_CLOSE && state != nullptr) {
        state->accepted = false;
        state->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

std::optional<std::string> promptTextDialog(
        GLFWwindow* ownerWindow, const std::string& title, const std::string& label,
        const std::string& initialText, const bool selectStemOnly) {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = renameDialogProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = RENAME_DIALOG_CLASS;
    RegisterClassExW(&wc);

    HWND ownerHwnd = hwndOf(ownerWindow);
    constexpr int DLG_W = 460;
    constexpr int DLG_H = 154;
    int dlgX = CW_USEDEFAULT;
    int dlgY = CW_USEDEFAULT;
    if (ownerHwnd != nullptr) {
        RECT rc{};
        if (GetWindowRect(ownerHwnd, &rc)) {
            dlgX = rc.left + ((rc.right - rc.left) - DLG_W) / 2;
            dlgY = rc.top + ((rc.bottom - rc.top) - DLG_H) / 2;
        }
    }

    const std::wstring wTitle = utf8ToWide(title);
    const std::wstring wLabel = utf8ToWide(label);
    const std::wstring wInitial = utf8ToWide(initialText);

    HWND dlg = CreateWindowExW(
            WS_EX_DLGMODALFRAME,
            RENAME_DIALOG_CLASS,
            wTitle.c_str(),
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            dlgX, dlgY, DLG_W, DLG_H,
            ownerHwnd,
            nullptr,
            instance,
            nullptr);
    if (dlg == nullptr) return std::nullopt;

    RenameDialogState state;
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

    HDC hdc = GetDC(dlg);
    const int dpi = hdc != nullptr ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
    if (hdc != nullptr) ReleaseDC(dlg, hdc);
    HFONT font = CreateFontW(
            -MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    RECT client{};
    GetClientRect(dlg, &client);
    const int cw = client.right - client.left;
    const int pad = 14;

    HWND lbl = CreateWindowExW(
            0, L"STATIC", wLabel.c_str(),
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            pad, 12, cw - pad * 2, 18,
            dlg, nullptr, instance, nullptr);

    state.editHwnd = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", wInitial.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            pad, 36, cw - pad * 2, 26,
            dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_RENAME_EDIT)), instance, nullptr);

    constexpr int BTN_W = 88;
    constexpr int BTN_H = 28;
    HWND okBtn = CreateWindowExW(
            0, L"BUTTON", L"Rename",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            cw - pad - BTN_W * 2 - 8, 76, BTN_W, BTN_H,
            dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_RENAME_OK)), instance, nullptr);

    HWND cancelBtn = CreateWindowExW(
            0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            cw - pad - BTN_W, 76, BTN_W, BTN_H,
            dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_RENAME_CANCEL)), instance, nullptr);

    if (font != nullptr) {
        if (lbl) SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (state.editHwnd) SendMessageW(state.editHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (okBtn) SendMessageW(okBtn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (cancelBtn) SendMessageW(cancelBtn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }

    if (state.editHwnd != nullptr) {
        SetWindowLongPtrW(state.editHwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
        state.origEditProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(state.editHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(renameEditSubclassProc)));
        size_t selEnd = wInitial.size();
        if (selectStemOnly) {
            const size_t dot = wInitial.rfind(L'.');
            if (dot != std::wstring::npos && dot > 0) {
                selEnd = dot;
            }
        }
        SendMessageW(state.editHwnd, EM_SETSEL, 0, static_cast<LPARAM>(selEnd));
    }

    if (ownerHwnd != nullptr) EnableWindow(ownerHwnd, FALSE);
    ShowWindow(dlg, SW_SHOWNORMAL);
    UpdateWindow(dlg);
    SetForegroundWindow(dlg);
    if (state.editHwnd != nullptr) SetFocus(state.editHwnd);

    MSG msg{};
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (state.editHwnd != nullptr && state.origEditProc != nullptr) {
        SetWindowLongPtrW(state.editHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(state.origEditProc));
    }
    if (ownerHwnd != nullptr) {
        EnableWindow(ownerHwnd, TRUE);
        SetForegroundWindow(ownerHwnd);
        SetFocus(ownerHwnd);
    }
    DestroyWindow(dlg);
    if (font != nullptr) DeleteObject(font);
    UnregisterClassW(RENAME_DIALOG_CLASS, instance);

    if (!state.accepted) return std::nullopt;
    return wideToUtf8(state.resultText);
}

MoveFileOutcome moveFilePreservingTimestamps(
        const std::filesystem::path& src,
        const std::filesystem::path& destDir,
        std::filesystem::path& finalDest,
        std::string& errorOut,
        MoveProgressCallbacks* progress) {
    if (progress != nullptr && progress->cancelRequested != nullptr &&
        progress->cancelRequested->load(std::memory_order_relaxed)) {
        return MoveFileOutcome::Cancelled;
    }

    std::error_code ec;
    if (!std::filesystem::exists(src, ec) || ec) {
        return MoveFileOutcome::Missing;
    }

    WIN32_FILE_ATTRIBUTE_DATA attr{};
    const bool hasTimes = GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &attr) != 0;

    std::filesystem::path candidate = destDir / src.filename();
    if (std::filesystem::exists(candidate, ec) && !ec) {
        std::error_code eqEc;
        if (std::filesystem::equivalent(src, candidate, eqEc) && !eqEc) {
            finalDest = src;
            return MoveFileOutcome::Moved;
        }
        const std::wstring stem = src.stem().wstring();
        const std::wstring ext = src.extension().wstring();
        for (int suffix = 1; suffix < 100000; suffix++) {
            std::filesystem::path next = destDir / (stem + L" (" + std::to_wstring(suffix) + L")" + ext);
            std::error_code nextEc;
            if (!std::filesystem::exists(next, nextEc) && !nextEc) {
                candidate = std::move(next);
                break;
            }
        }
    }

    if (progress != nullptr && progress->subProgress0To1000 != nullptr) {
        progress->subProgress0To1000->store(0, std::memory_order_relaxed);
    }

    const BOOL ok = MoveFileWithProgressW(
            src.c_str(),
            candidate.c_str(),
            progress != nullptr ? moveFileProgressCallback : nullptr,
            progress,
            MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        const DWORD err = GetLastError();
        if (err == ERROR_REQUEST_ABORTED ||
            (progress != nullptr && progress->cancelRequested != nullptr &&
             progress->cancelRequested->load(std::memory_order_relaxed))) {
            return MoveFileOutcome::Cancelled;
        }
        errorOut = "MoveFileWithProgressW failed (" + std::to_string(err) + ") for " + utf8FromPath(src);
        return MoveFileOutcome::Failed;
    }

    if (hasTimes) {
        HANDLE hFile = CreateFileW(
                candidate.c_str(),
                FILE_WRITE_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            SetFileTime(hFile, &attr.ftCreationTime, &attr.ftLastAccessTime, &attr.ftLastWriteTime);
            CloseHandle(hFile);
        }
    }

    if (progress != nullptr && progress->subProgress0To1000 != nullptr) {
        progress->subProgress0To1000->store(1000, std::memory_order_relaxed);
    }
    finalDest = std::move(candidate);
    return MoveFileOutcome::Moved;
}

bool recycleFileToTrash(GLFWwindow* ownerWindow, const std::filesystem::path& filePath, std::string& errorOut) {
    if (filePath.empty()) return false;
    const std::filesystem::path full = resolveFullPath(filePath);
    std::error_code ec;
    if (!std::filesystem::exists(full, ec) || ec) {
        return true;
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninit = SUCCEEDED(comHr);
    if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE) {
        errorOut = "CoInitializeEx failed while recycling file";
        return false;
    }

    bool recycled = false;
    IFileOperation* op = nullptr;
    HRESULT hr = CoCreateInstance(
            CLSID_FileOperation, nullptr, CLSCTX_ALL,
            IID_IFileOperation, reinterpret_cast<void**>(&op));
    if (SUCCEEDED(hr) && op != nullptr) {
        op->SetOwnerWindow(hwndOf(ownerWindow));
        op->SetOperationFlags(
                FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);

        IShellItem* item = nullptr;
        hr = SHCreateItemFromParsingName(full.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(&item));
        if (SUCCEEDED(hr) && item != nullptr) {
            hr = op->DeleteItem(item, nullptr);
            if (SUCCEEDED(hr)) {
                hr = op->PerformOperations();
                BOOL aborted = FALSE;
                op->GetAnyOperationsAborted(&aborted);
                if (SUCCEEDED(hr) && !aborted) {
                    std::error_code checkEc;
                    recycled = !std::filesystem::exists(full, checkEc);
                }
            }
            item->Release();
        }
        op->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
    if (!recycled) {
        errorOut = "Could not move file to Recycle Bin: " + utf8FromPath(full);
    }
    return recycled;
}

namespace {

std::wstring normalizeWinPathKey(std::wstring s) {
    if (s.rfind(L"\\\\?\\", 0) == 0) {
        s.erase(0, 4);
    }
    for (wchar_t& ch : s) {
        if (ch == L'/') ch = L'\\';
    }
    while (s.size() > 1 && s.back() == L'\\') {
        if (s.size() == 3 && s[1] == L':') break;
        s.pop_back();
    }
    if (!s.empty()) {
        CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    }
    return s;
}

class RecycleProgressSink final : public IFileOperationProgressSink {
public:
    RecycleProgressSink(
            const std::vector<std::filesystem::path>& originalPaths,
            const std::vector<std::filesystem::path>& resolvedPaths,
            const std::unordered_map<std::wstring, size_t>& pathToIndex,
            std::vector<uint8_t>& reported,
            const BatchRecycleCallbacks& callbacks)
        : originalPaths_(originalPaths),
          resolvedPaths_(resolvedPaths),
          pathToIndex_(pathToIndex),
          reported_(reported),
          callbacks_(callbacks) {}

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG next = static_cast<ULONG>(refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (next == 0) delete this;
        return next;
    }

    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }

    IFACEMETHODIMP UpdateProgress(UINT, UINT) override {
        return isCancelled() ? E_ABORT : S_OK;
    }

    IFACEMETHODIMP PreDeleteItem(DWORD, IShellItem* psiItem) override {
        if (isCancelled()) return E_ABORT;
        const size_t idx = resolveIndex(psiItem);
        if (idx < originalPaths_.size() && callbacks_.onItemStarting) {
            callbacks_.onItemStarting(idx, originalPaths_[idx]);
        }
        return S_OK;
    }

    IFACEMETHODIMP PostDeleteItem(
            DWORD, IShellItem* psiItem, const HRESULT hrDelete, IShellItem* psiNewlyCreated) override {
        const size_t idx = resolveIndex(psiItem);
        if (idx < originalPaths_.size() && !reported_[idx]) {
            reported_[idx] = 1;
            bool ok = false;
            if (SUCCEEDED(hrDelete)) {
                if (psiNewlyCreated != nullptr) {
                    ok = true;
                } else {
                    std::error_code ec;
                    ok = !std::filesystem::exists(resolvedPaths_[idx], ec);
                }
            }
            if (callbacks_.onItemFinished) {
                std::string err;
                if (!ok) {
                    err = "Could not move file to Recycle Bin: " + utf8FromPath(resolvedPaths_[idx]);
                }
                callbacks_.onItemFinished(idx, originalPaths_[idx], ok, err);
            }
        }
        return isCancelled() ? E_ABORT : S_OK;
    }

private:
    bool isCancelled() const {
        return callbacks_.cancelRequested != nullptr &&
               callbacks_.cancelRequested->load(std::memory_order_relaxed);
    }

    size_t resolveIndex(IShellItem* psiItem) const {
        if (psiItem == nullptr) return static_cast<size_t>(-1);
        PWSTR rawPath = nullptr;
        if (FAILED(psiItem->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || rawPath == nullptr) {
            return static_cast<size_t>(-1);
        }
        const std::wstring key = normalizeWinPathKey(std::wstring(rawPath));
        CoTaskMemFree(rawPath);
        if (const auto it = pathToIndex_.find(key); it != pathToIndex_.end()) {
            return it->second;
        }
        return static_cast<size_t>(-1);
    }

    std::atomic<long> refCount_{1};
    const std::vector<std::filesystem::path>& originalPaths_;
    const std::vector<std::filesystem::path>& resolvedPaths_;
    const std::unordered_map<std::wstring, size_t>& pathToIndex_;
    std::vector<uint8_t>& reported_;
    const BatchRecycleCallbacks& callbacks_;
};

}  // namespace

void recycleFilesToTrash(
        GLFWwindow* ownerWindow,
        const std::vector<std::filesystem::path>& filePaths,
        const BatchRecycleCallbacks& callbacks) {
    if (filePaths.empty()) return;

    const auto isCancelled = [&]() {
        return callbacks.cancelRequested != nullptr &&
               callbacks.cancelRequested->load(std::memory_order_relaxed);
    };

    const size_t total = filePaths.size();
    std::vector<std::filesystem::path> resolvedPaths(total);
    std::vector<uint8_t> reported(total, 0);
    std::unordered_map<std::wstring, size_t> pathToIndex;
    pathToIndex.reserve(total);

    // Group existing files by parent directory so each folder becomes a single IShellItemArray.
    struct DirGroup {
        std::filesystem::path dirPath;
        std::vector<size_t> indices;
    };
    std::vector<DirGroup> groups;
    std::unordered_map<std::wstring, size_t> dirKeyToGroup;

    for (size_t i = 0; i < total; i++) {
        if (isCancelled()) return;
        resolvedPaths[i] = resolveFullPath(filePaths[i]);
        std::error_code ec;
        if (resolvedPaths[i].empty() || !std::filesystem::exists(resolvedPaths[i], ec) || ec) {
            reported[i] = 1;
            if (callbacks.onItemFinished) {
                callbacks.onItemFinished(i, filePaths[i], true, {});
            }
            continue;
        }
        pathToIndex[normalizeWinPathKey(resolvedPaths[i].wstring())] = i;
        const std::filesystem::path parent = resolvedPaths[i].parent_path();
        const std::wstring dirKey = normalizeWinPathKey(parent.wstring());
        auto [it, inserted] = dirKeyToGroup.emplace(dirKey, groups.size());
        if (inserted) {
            groups.push_back({parent, {i}});
        } else {
            groups[it->second].indices.push_back(i);
        }
    }

    if (groups.empty() || isCancelled()) return;

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninit = SUCCEEDED(comHr);
    if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE) {
        for (size_t i = 0; i < total; i++) {
            if (!reported[i]) {
                reported[i] = 1;
                if (callbacks.onItemFinished) {
                    callbacks.onItemFinished(i, filePaths[i], false, "CoInitializeEx failed while recycling files");
                }
            }
        }
        return;
    }

    IFileOperation* op = nullptr;
    HRESULT hr = CoCreateInstance(
            CLSID_FileOperation, nullptr, CLSCTX_ALL,
            IID_IFileOperation, reinterpret_cast<void**>(&op));
    if (SUCCEEDED(hr) && op != nullptr) {
        op->SetOwnerWindow(hwndOf(ownerWindow));
        op->SetOperationFlags(
                FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION |
                FOF_SILENT | FOF_NOERRORUI | FOF_NORECURSION);

        auto* sink = new RecycleProgressSink(filePaths, resolvedPaths, pathToIndex, reported, callbacks);
        DWORD cookie = 0;
        const bool advised = SUCCEEDED(op->Advise(sink, &cookie));

        bool queuedAny = false;
        for (const DirGroup& group : groups) {
            if (isCancelled()) break;

            PIDLIST_ABSOLUTE parentPidl = nullptr;
            IShellFolder* parentFolder = nullptr;
            bool boundParent = false;
            if (!group.dirPath.empty() &&
                SUCCEEDED(SHParseDisplayName(group.dirPath.c_str(), nullptr, &parentPidl, 0, nullptr)) &&
                parentPidl != nullptr) {
                if (SUCCEEDED(SHBindToObject(nullptr, parentPidl, nullptr, IID_IShellFolder,
                                             reinterpret_cast<void**>(&parentFolder))) &&
                    parentFolder != nullptr) {
                    boundParent = true;
                }
            }

            if (boundParent) {
                std::vector<PCUITEMID_CHILD> childPidls;
                childPidls.reserve(group.indices.size());
                std::vector<size_t> fallbackIndices;

                for (const size_t idx : group.indices) {
                    if (isCancelled()) break;
                    std::wstring fname = resolvedPaths[idx].filename().wstring();
                    PITEMID_CHILD childPidl = nullptr;
                    if (!fname.empty() &&
                        SUCCEEDED(parentFolder->ParseDisplayName(
                                nullptr, nullptr, fname.data(), nullptr, &childPidl, nullptr)) &&
                        childPidl != nullptr) {
                        childPidls.push_back(childPidl);
                    } else {
                        fallbackIndices.push_back(idx);
                    }
                }

                if (!childPidls.empty() && !isCancelled()) {
                    IShellItemArray* itemArray = nullptr;
                    if (SUCCEEDED(SHCreateShellItemArray(
                                parentPidl, parentFolder,
                                static_cast<UINT>(childPidls.size()),
                                childPidls.data(),
                                &itemArray)) &&
                        itemArray != nullptr) {
                        if (SUCCEEDED(op->DeleteItems(itemArray))) {
                            queuedAny = true;
                        }
                        itemArray->Release();
                    } else {
                        for (const size_t idx : group.indices) {
                            fallbackIndices.push_back(idx);
                        }
                    }
                }

                for (PCUITEMID_CHILD pidl : childPidls) {
                    ILFree(const_cast<PITEMID_CHILD>(pidl));
                }
                parentFolder->Release();
                ILFree(parentPidl);

                for (const size_t idx : fallbackIndices) {
                    if (isCancelled()) break;
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(SHCreateItemFromParsingName(
                                resolvedPaths[idx].c_str(), nullptr, IID_IShellItem,
                                reinterpret_cast<void**>(&item))) &&
                        item != nullptr) {
                        if (SUCCEEDED(op->DeleteItem(item, nullptr))) {
                            queuedAny = true;
                        }
                        item->Release();
                    }
                }
            } else {
                if (parentPidl != nullptr) ILFree(parentPidl);
                for (const size_t idx : group.indices) {
                    if (isCancelled()) break;
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(SHCreateItemFromParsingName(
                                resolvedPaths[idx].c_str(), nullptr, IID_IShellItem,
                                reinterpret_cast<void**>(&item))) &&
                        item != nullptr) {
                        if (SUCCEEDED(op->DeleteItem(item, nullptr))) {
                            queuedAny = true;
                        }
                        item->Release();
                    }
                }
            }
        }

        if (queuedAny && !isCancelled()) {
            op->PerformOperations();
        }

        if (advised) {
            op->Unadvise(cookie);
        }
        sink->Release();
        op->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }

    // If not canceled, report any remaining items that were not visited by PostDeleteItem.
    if (!isCancelled()) {
        for (size_t i = 0; i < total; i++) {
            if (!reported[i]) {
                reported[i] = 1;
                std::error_code ec;
                const bool gone = !std::filesystem::exists(resolvedPaths[i], ec);
                if (callbacks.onItemFinished) {
                    callbacks.onItemFinished(
                            i, filePaths[i], gone,
                            gone ? std::string{} : ("Could not move file to Recycle Bin: " + utf8FromPath(resolvedPaths[i])));
                }
            }
        }
    }
}

std::optional<std::array<uint8_t, 32>> computeFileSha256(
        const std::filesystem::path& filePath,
        const std::atomic<bool>* cancelFlag,
        std::atomic<int>* subProgress0To1000) {
    HANDLE hFile = CreateFileW(
            filePath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return std::nullopt;

    LARGE_INTEGER fileSize{};
    GetFileSizeEx(hFile, &fileSize);

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    std::optional<std::array<uint8_t, 32>> digest;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        DWORD objLen = 0;
        DWORD cbData = 0;
        if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                              sizeof(objLen), &cbData, 0) == 0 && objLen > 0) {
            std::vector<uint8_t> hashObj(objLen);
            if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
                std::vector<uint8_t> buf(256u * 1024u);
                uint64_t totalRead = 0;
                bool ok = true;
                for (;;) {
                    if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_relaxed)) {
                        ok = false;
                        break;
                    }
                    DWORD bytesRead = 0;
                    if (!ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &bytesRead, nullptr)) {
                        ok = false;
                        break;
                    }
                    if (bytesRead == 0) break;
                    if (BCryptHashData(hHash, buf.data(), bytesRead, 0) != 0) {
                        ok = false;
                        break;
                    }
                    totalRead += bytesRead;
                    if (subProgress0To1000 != nullptr && fileSize.QuadPart > 0) {
                        const double frac = std::clamp(
                                static_cast<double>(totalRead) / static_cast<double>(fileSize.QuadPart),
                                0.0, 1.0);
                        subProgress0To1000->store(static_cast<int>(std::lround(frac * 1000.0)), std::memory_order_relaxed);
                    }
                }
                if (ok) {
                    std::array<uint8_t, 32> out{};
                    if (BCryptFinishHash(hHash, out.data(), static_cast<DWORD>(out.size()), 0) == 0) {
                        digest = out;
                    }
                }
                BCryptDestroyHash(hHash);
            }
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    CloseHandle(hFile);
    return digest;
}

// ---- 2D Text Rendering onto RGBA Buffers ----

void drawCenteredTextOnRgba(
        uint8_t* rgba, const int imgWidth, const int imgHeight,
        const int rectLeft, const int rectTop, const int rectRight, const int rectBottom,
        const std::string& utf8Text, const int pixelHeight, const bool bold,
        const uint8_t r, const uint8_t g, const uint8_t b, const bool wordWrap) {
    if (rgba == nullptr || imgWidth <= 0 || imgHeight <= 0 || utf8Text.empty()) return;

    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    if (screenDc != nullptr) ReleaseDC(nullptr, screenDc);
    if (memDc == nullptr) return;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = imgWidth;
    bmi.bmiHeader.biHeight = -imgHeight;  // Top-down 32-bit BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (bmp == nullptr || dibBits == nullptr) {
        if (bmp != nullptr) DeleteObject(bmp);
        DeleteDC(memDc);
        return;
    }

    HGDIOBJ oldBmp = SelectObject(memDc, bmp);
    auto* bgra = static_cast<uint8_t*>(dibBits);
    const size_t pixels = static_cast<size_t>(imgWidth) * static_cast<size_t>(imgHeight);
    for (size_t i = 0; i < pixels; i++) {
        bgra[i * 4 + 0] = rgba[i * 4 + 2];
        bgra[i * 4 + 1] = rgba[i * 4 + 1];
        bgra[i * 4 + 2] = rgba[i * 4 + 0];
        bgra[i * 4 + 3] = 255;
    }

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(r, g, b));
    HFONT font = CreateFontW(
            -pixelHeight, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ oldFont = font != nullptr ? SelectObject(memDc, font) : nullptr;

    const std::wstring wText = utf8ToWide(utf8Text);
    RECT drawRect{rectLeft, rectTop, rectRight, rectBottom};
    const UINT fmt = wordWrap
            ? (DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS | DT_NOPREFIX)
            : (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    DrawTextW(memDc, wText.c_str(), -1, &drawRect, fmt);

    if (oldFont != nullptr) SelectObject(memDc, oldFont);
    if (font != nullptr) DeleteObject(font);
    SelectObject(memDc, oldBmp);

    for (size_t i = 0; i < pixels; i++) {
        rgba[i * 4 + 0] = bgra[i * 4 + 2];
        rgba[i * 4 + 1] = bgra[i * 4 + 1];
        rgba[i * 4 + 2] = bgra[i * 4 + 0];
    }

    DeleteObject(bmp);
    DeleteDC(memDc);
}

// ---- WindowHost::Impl (Win32 Native Windowing, Menus, & Dialogs) ----

struct WindowHost::Impl {
    struct SlotData {
        GLFWwindow* window = nullptr;
        HWND hwnd = nullptr;
        WNDPROC originalWndProc = nullptr;
        PixelRect clipRect;
    };

    WindowHostCallbacks cb;
    SlotData slots[2];
    int currentActiveSlot = 0;
    bool shown = false;
    bool windowFocused = true;

    HWND ownerHwnd = nullptr;
    HICON appIconBig = nullptr;
    HICON appIconSmall = nullptr;

    bool thumbDragTracking = false;
    POINT thumbDragStart{};

    // Cursor auto-hide & shape state.
    POINT lastCursorPos{};
    std::chrono::steady_clock::time_point lastCursorMoveTime{};
    bool cursorHidden = false;
    bool contextMenuOpen = false;
    CursorShape cursorShape = CursorShape::Arrow;

    static HCURSOR cursorHandleForShape(const CursorShape shape) {
        switch (shape) {
            case CursorShape::Hand:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND));
            case CursorShape::ResizeEW:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE));
            case CursorShape::Arrow:
            default:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        }
    }

    // Modeless metadata window state.
    HWND infoHwnd = nullptr;
    HWND infoEditHwnd = nullptr;
    WNDPROC originalInfoEditProc = nullptr;
    HFONT infoFont = nullptr;
    RECT infoSavedRect{};
    bool hasInfoSavedRect = false;
    bool infoDarkMode = false;

    // Progress dialog state.
    HWND progressHwnd = nullptr;
    HWND progressLabel = nullptr;
    HWND progressBar = nullptr;
    HWND progressCancelBtn = nullptr;
    HFONT progressFont = nullptr;
    std::atomic<bool>* progressCancelFlag = nullptr;

    SlotData* findSlot(HWND hwnd) {
        for (SlotData& s : slots) {
            if (s.hwnd == hwnd) return &s;
        }
        return nullptr;
    }

    HWND activeHwnd() const {
        return slots[currentActiveSlot].hwnd;
    }

    void requestCancelProgress() {
        if (progressCancelFlag != nullptr) {
            progressCancelFlag->store(true, std::memory_order_relaxed);
        }
        if (progressCancelBtn != nullptr) {
            EnableWindow(progressCancelBtn, FALSE);
            SetWindowTextW(progressCancelBtn, L"Canceling...");
        }
        if (progressLabel != nullptr) {
            SetWindowTextW(progressLabel, L"Canceling, finishing current item...");
        }
    }

    void closeMetadataInternal(const int focusSlotIndex) {
        if (infoHwnd == nullptr) return;
        if (GetWindowRect(infoHwnd, &infoSavedRect)) {
            hasInfoSavedRect = true;
        }
        if (infoEditHwnd != nullptr && originalInfoEditProc != nullptr) {
            SetWindowLongPtrW(infoEditHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalInfoEditProc));
            originalInfoEditProc = nullptr;
        }
        if (infoEditHwnd != nullptr) gHwndToHost.erase(infoEditHwnd);
        gHwndToHost.erase(infoHwnd);
        HWND toDestroy = infoHwnd;
        infoHwnd = nullptr;
        infoEditHwnd = nullptr;
        DestroyWindow(toDestroy);

        if (shown && focusSlotIndex >= 0 && focusSlotIndex < 2) {
            HWND target = slots[focusSlotIndex].hwnd;
            if (target != nullptr && IsWindow(target)) {
                SetForegroundWindow(target);
                SetFocus(target);
            }
        }
    }

    bool isPointOverImageBody(HWND hwnd, const POINT screenPt) const {
        if (hwnd == nullptr || WindowFromPoint(screenPt) != hwnd) return false;
        if (cb.isMonitorBackdropActive && cb.isMonitorBackdropActive()) return true;
        RECT rc{};
        if (!GetWindowRect(hwnd, &rc)) return false;
        return screenPt.x >= rc.left + RESIZE_BORDER_PX &&
               screenPt.x < rc.right - RESIZE_BORDER_PX &&
               screenPt.y >= rc.top + RESIZE_BORDER_PX &&
               screenPt.y < rc.bottom - RESIZE_BORDER_PX;
    }

    void resetCursorIdle(const int activeSlot, const bool unhide) {
        GetCursorPos(&lastCursorPos);
        lastCursorMoveTime = std::chrono::steady_clock::now();
        if (unhide && cursorHidden) {
            cursorHidden = false;
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
            HWND h = (activeSlot >= 0 && activeSlot < 2) ? slots[activeSlot].hwnd : activeHwnd();
            if (h != nullptr) {
                PostMessageW(h, WM_SETCURSOR, reinterpret_cast<WPARAM>(h), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            }
        }
    }
    inline static std::unordered_map<HWND, Impl*> gHwndToHost;
    inline static int gHostRefCount = 0;

    static Impl* findHost(HWND hwnd) {
        if (hwnd == nullptr) return nullptr;
        const auto it = gHwndToHost.find(hwnd);
        return (it != gHwndToHost.end()) ? it->second : nullptr;
    }

    static LRESULT CALLBACK ownerWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        if (cs != nullptr && cs->lpCreateParams != nullptr) {
            gHwndToHost[hwnd] = static_cast<Impl*>(cs->lpCreateParams);
        }
    }
    Impl* host = findHost(hwnd);
    if (msg == WM_CLOSE) {
        if (host != nullptr) {
            if (host->cb.isTransferInProgress && host->cb.isTransferInProgress()) {
                if (host->progressHwnd != nullptr) {
                    SetForegroundWindow(host->progressHwnd);
                    FlashWindow(host->progressHwnd, TRUE);
                }
                return 0;
            }
            if (host->cb.onCloseRequested) {
                host->cb.onCloseRequested();
            }
        }
        return 0;
    }
    if (msg == WM_ACTIVATE && LOWORD(wParam) != WA_INACTIVE && HIWORD(wParam) == 0) {
        if (host != nullptr && host->shown && host->activeHwnd() != nullptr) {
            HWND target = host->activeHwnd();
            SetWindowPos(target, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetForegroundWindow(target);
            SetFocus(target);
        }
        return 0;
    }
    if (msg == WM_SETFOCUS) {
        if (host != nullptr && host->shown && !IsIconic(hwnd) && host->activeHwnd() != nullptr) {
            SetFocus(host->activeHwnd());
        }
        return 0;
    }
    if (msg == WM_SIZE && wParam == SIZE_RESTORED) {
        if (host != nullptr && host->shown && host->activeHwnd() != nullptr) {
            HWND target = host->activeHwnd();
            SetWindowPos(target, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetForegroundWindow(target);
            SetFocus(target);
            if (host->cb.onNeedRender) host->cb.onNeedRender();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

    static LRESULT CALLBACK metadataEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Impl* host = findHost(hwnd);
    if (msg == WM_CHAR && wParam == 1) {
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (ctrl && !alt && wParam == 'A') {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if ((!ctrl && !alt && wParam == 'I') || wParam == VK_ESCAPE) {
            if (host != nullptr) {
                host->closeMetadataInternal(host->currentActiveSlot);
            }
            return 0;
        }
    }
    if (host != nullptr && host->originalInfoEditProc != nullptr) {
        return CallWindowProcW(host->originalInfoEditProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

    static LRESULT CALLBACK metadataWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        if (cs != nullptr && cs->lpCreateParams != nullptr) {
            gHwndToHost[hwnd] = static_cast<Impl*>(cs->lpCreateParams);
        }
    }
    Impl* host = findHost(hwnd);
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) &&
        host != nullptr && host->infoDarkMode) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, RGB(0, 0, 0));
        return reinterpret_cast<LRESULT>(GetStockObject(BLACK_BRUSH));
    }
    if (msg == WM_ERASEBKGND && host != nullptr && host->infoDarkMode) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }
    if (msg == WM_SETTINGCHANGE && host != nullptr) {
        const bool nowDark = isSystemDarkMode();
        if (nowDark != host->infoDarkMode) {
            host->infoDarkMode = nowDark;
            applyImmersiveDarkTitleBar(hwnd, nowDark);
            InvalidateRect(hwnd, nullptr, TRUE);
            if (host->infoEditHwnd != nullptr) {
                InvalidateRect(host->infoEditHwnd, nullptr, TRUE);
            }
        }
    }
    if (msg == WM_SIZE && host != nullptr && host->infoEditHwnd != nullptr) {
        RECT client{};
        GetClientRect(hwnd, &client);
        MoveWindow(host->infoEditHwnd, 0, 0,
                client.right - client.left, client.bottom - client.top, TRUE);
        return 0;
    }
    if (msg == WM_SETFOCUS && host != nullptr && host->infoEditHwnd != nullptr) {
        SetFocus(host->infoEditHwnd);
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if ((!ctrl && !alt && wParam == 'I') || wParam == VK_ESCAPE) {
            if (host != nullptr) {
                host->closeMetadataInternal(host->currentActiveSlot);
            }
            return 0;
        }
    }
    if (msg == WM_CLOSE) {
        if (host != nullptr) {
            host->closeMetadataInternal(host->currentActiveSlot);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

    static LRESULT CALLBACK progressWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        if (cs != nullptr && cs->lpCreateParams != nullptr) {
            gHwndToHost[hwnd] = static_cast<Impl*>(cs->lpCreateParams);
        }
    }
    Impl* host = findHost(hwnd);
    if (msg == WM_COMMAND) {
        const WORD id = LOWORD(wParam);
        if ((id == ID_MOVE_PROGRESS_CANCEL || id == IDCANCEL) && host != nullptr) {
            host->requestCancelProgress();
            return 0;
        }
    }
    if ((msg == WM_KEYDOWN && wParam == VK_ESCAPE) || msg == WM_CLOSE) {
        if (host != nullptr) {
            host->requestCancelProgress();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

    static LRESULT CALLBACK borderlessWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    try {
    Impl* host = findHost(hwnd);
    const bool transferActive = host != nullptr && host->cb.isTransferInProgress &&
            host->cb.isTransferInProgress();
    const bool thumbMode = host != nullptr && host->cb.isThumbnailMode &&
            host->cb.isThumbnailMode();

    if (msg == WM_DISPLAYCHANGE && host != nullptr && host->cb.onDisplayChanged) {
        host->cb.onDisplayChanged();
    }
    if ((msg == WM_SETTINGCHANGE || msg == WM_DWMCOLORIZATIONCOLORCHANGED || msg == WM_THEMECHANGED) &&
        host != nullptr && host->cb.onThemeChanged) {
        host->cb.onThemeChanged();
    }
    if (msg == WM_ACTIVATE && host != nullptr) {
        const bool nowFocused = (LOWORD(wParam) != WA_INACTIVE);
        if (nowFocused != host->windowFocused) {
            host->windowFocused = nowFocused;
            if (host->cb.onFocusChanged) {
                host->cb.onFocusChanged(nowFocused);
            }
        }
    }
    if (msg == WM_CLOSE && transferActive) {
        if (host->progressHwnd != nullptr) {
            SetForegroundWindow(host->progressHwnd);
            FlashWindow(host->progressHwnd, TRUE);
        }
        return 0;
    }
    if (msg == WM_NCHITTEST) {
        if (host != nullptr && host->cb.isMonitorBackdropActive &&
            host->cb.isMonitorBackdropActive()) {
            return HTCLIENT;
        }
        const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));

        if (thumbMode && host->cb.hitTestExplorerChrome) {
            POINT clientPt{x, y};
            if (ScreenToClient(hwnd, &clientPt)) {
                const ChromeHit hit = host->cb.hitTestExplorerChrome(clientPt.x, clientPt.y);
                switch (hit) {
                    case ChromeHit::Caption: return HTCAPTION;
                    case ChromeHit::ResizeLeft: return HTLEFT;
                    case ChromeHit::ResizeRight: return HTRIGHT;
                    case ChromeHit::ResizeTop: return HTTOP;
                    case ChromeHit::ResizeBottom: return HTBOTTOM;
                    case ChromeHit::ResizeTopLeft: return HTTOPLEFT;
                    case ChromeHit::ResizeTopRight: return HTTOPRIGHT;
                    case ChromeHit::ResizeBottomLeft: return HTBOTTOMLEFT;
                    case ChromeHit::ResizeBottomRight: return HTBOTTOMRIGHT;
                    default: return HTCLIENT;
                }
            }
            return HTCLIENT;
        }

        RECT rect{};
        GetWindowRect(hwnd, &rect);
        const bool onLeft = x >= rect.left && x < rect.left + RESIZE_BORDER_PX;
        const bool onRight = x < rect.right && x >= rect.right - RESIZE_BORDER_PX;
        const bool onTop = y >= rect.top && y < rect.top + RESIZE_BORDER_PX;
        const bool onBottom = y < rect.bottom && y >= rect.bottom - RESIZE_BORDER_PX;

        if (onTop && onLeft) return HTTOPLEFT;
        if (onTop && onRight) return HTTOPRIGHT;
        if (onBottom && onLeft) return HTBOTTOMLEFT;
        if (onBottom && onRight) return HTBOTTOMRIGHT;
        if (onLeft) return HTLEFT;
        if (onRight) return HTRIGHT;
        if (onTop) return HTTOP;
        if (onBottom) return HTBOTTOM;

        if (thumbMode && host->cb.hitTestThumbnail) {
            POINT clientPt{x, y};
            if (ScreenToClient(hwnd, &clientPt) && host->cb.hitTestThumbnail(clientPt.x, clientPt.y) >= 0) {
                return HTCLIENT;
            }
            return HTCAPTION;
        }
        if (host != nullptr && host->cb.isImageZoomed && host->cb.isImageZoomed()) {
            return HTCLIENT;
        }
        return HTCAPTION;
    }
    if (msg == WM_NCLBUTTONDOWN) {
        WPARAM wmsz = 0;
        switch (wParam) {
            case HTLEFT:        wmsz = WMSZ_LEFT; break;
            case HTRIGHT:       wmsz = WMSZ_RIGHT; break;
            case HTTOP:         wmsz = WMSZ_TOP; break;
            case HTBOTTOM:      wmsz = WMSZ_BOTTOM; break;
            case HTTOPLEFT:     wmsz = WMSZ_TOPLEFT; break;
            case HTTOPRIGHT:    wmsz = WMSZ_TOPRIGHT; break;
            case HTBOTTOMLEFT:  wmsz = WMSZ_BOTTOMLEFT; break;
            case HTBOTTOMRIGHT: wmsz = WMSZ_BOTTOMRIGHT; break;
            default: break;
        }
        if (wmsz != 0) {
            if (host != nullptr) {
                host->resetCursorIdle(host->currentActiveSlot, true);
            }
            SendMessageW(hwnd, WM_SYSCOMMAND, SC_SIZE | wmsz, lParam);
            return 0;
        }
    }
    if ((msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE) && host != nullptr) {
        POINT pt{};
        GetCursorPos(&pt);
        if (pt.x != host->lastCursorPos.x || pt.y != host->lastCursorPos.y) {
            host->lastCursorPos = pt;
            host->lastCursorMoveTime = std::chrono::steady_clock::now();
            host->cursorHidden = false;
        }
    }
    if ((msg == WM_LBUTTONDOWN || msg == WM_NCLBUTTONDOWN ||
         msg == WM_RBUTTONDOWN || msg == WM_NCRBUTTONDOWN) && host != nullptr) {
        host->resetCursorIdle(host->currentActiveSlot, true);
    }
    if (msg == WM_SETCURSOR && host != nullptr && !host->contextMenuOpen) {
        const WORD hit = LOWORD(lParam);
        switch (hit) {
            case HTLEFT:
            case HTRIGHT:
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE)));
                return TRUE;
            case HTTOP:
            case HTBOTTOM:
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENS)));
                return TRUE;
            case HTTOPLEFT:
            case HTBOTTOMRIGHT:
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENWSE)));
                return TRUE;
            case HTTOPRIGHT:
            case HTBOTTOMLEFT:
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENESW)));
                return TRUE;
            default:
                break;
        }
        if (host->cursorHidden && !thumbMode) {
            if (hit == HTCLIENT || hit == HTCAPTION) {
                SetCursor(nullptr);
                return TRUE;
            }
        } else if (hit == HTCLIENT && thumbMode) {
            SetCursor(Impl::cursorHandleForShape(host->cursorShape));
            return TRUE;
        }
    }
    if (msg == WM_LBUTTONDOWN && thumbMode && !host->cb.hitTestExplorerChrome) {
        host->thumbDragTracking = true;
        host->thumbDragStart = {
                static_cast<int>(static_cast<short>(LOWORD(lParam))),
                static_cast<int>(static_cast<short>(HIWORD(lParam)))};
    }
    if (msg == WM_MOUSEMOVE && thumbMode && host->thumbDragTracking) {
        if ((wParam & MK_LBUTTON) != 0) {
            const int mx = static_cast<int>(static_cast<short>(LOWORD(lParam)));
            const int my = static_cast<int>(static_cast<short>(HIWORD(lParam)));
            if (std::abs(mx - host->thumbDragStart.x) > 4 ||
                std::abs(my - host->thumbDragStart.y) > 4) {
                host->thumbDragTracking = false;
                ReleaseCapture();
                SendMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
                return 0;
            }
        } else {
            host->thumbDragTracking = false;
        }
    }
    if ((msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE) && host != nullptr) {
        host->thumbDragTracking = false;
    }
    if ((msg == WM_XBUTTONDOWN || msg == WM_NCXBUTTONDOWN) && host != nullptr && !transferActive) {
        const WORD btn = GET_XBUTTON_WPARAM(wParam);
        if (btn == XBUTTON1 || btn == XBUTTON2) {
            return TRUE;
        }
    }
    if ((msg == WM_XBUTTONUP || msg == WM_NCXBUTTONUP) && host != nullptr && !transferActive) {
        const WORD btn = GET_XBUTTON_WPARAM(wParam);
        if (btn == XBUTTON1) {
            if (host->cb.onParentFolderRequested) host->cb.onParentFolderRequested();
            return TRUE;
        }
        if (btn == XBUTTON2) {
            if (host->cb.onForwardNavRequested) host->cb.onForwardNavRequested();
            return TRUE;
        }
    }
    if (msg == WM_APPCOMMAND && host != nullptr && !transferActive) {
        const WORD cmd = GET_APPCOMMAND_LPARAM(lParam);
        if (cmd == APPCOMMAND_BROWSER_BACKWARD) {
            if (host->cb.onParentFolderRequested) host->cb.onParentFolderRequested();
            return TRUE;
        }
        if (cmd == APPCOMMAND_BROWSER_FORWARD) {
            if (host->cb.onForwardNavRequested) host->cb.onForwardNavRequested();
            return TRUE;
        }
    }
    if (msg == WM_KEYDOWN && host != nullptr && !transferActive) {
        if (wParam == VK_BROWSER_BACK) {
            if (host->cb.onParentFolderRequested) host->cb.onParentFolderRequested();
            return 0;
        }
        if (wParam == VK_BROWSER_FORWARD) {
            if (host->cb.onForwardNavRequested) host->cb.onForwardNavRequested();
            return 0;
        }
    }
    if (msg == WM_NCRBUTTONDOWN) {
        return 0;
    }
    if ((msg == WM_NCRBUTTONUP || msg == WM_RBUTTONUP) && transferActive) {
        return 0;
    }
    if (msg == WM_NCRBUTTONUP || msg == WM_RBUTTONUP) {
        if (host != nullptr && host->cb.onContextMenuRequested) {
            POINT pt{};
            GetCursorPos(&pt);
            host->cb.onContextMenuRequested(pt.x, pt.y);
        }
        return 0;
    }
    if (msg == WM_ENTERSIZEMOVE && host != nullptr) {
        SetTimer(hwnd, 0x51A3, 12, nullptr);
    }
    if (msg == WM_TIMER && wParam == 0x51A3 && host != nullptr) {
        if (host->cb.onLiveResizeTick) {
            host->cb.onLiveResizeTick(false);
        }
        return 0;
    }
    if (msg == WM_EXITSIZEMOVE && host != nullptr) {
        KillTimer(hwnd, 0x51A3);
        if (host->cb.onLiveResizeTick) {
            host->cb.onLiveResizeTick(true);
        }
    }
    if (msg == WM_WINDOWPOSCHANGING) {
        auto* pos = reinterpret_cast<WINDOWPOS*>(lParam);
        // Only suppress bitblt copying when the window is actually resizing;
        // setting SWP_NOCOPYBITS on pure moves or show causes DWM to discard live Vulkan pixels!
        if ((pos->flags & SWP_NOSIZE) == 0) {
            pos->flags |= SWP_NOCOPYBITS;
        }
    }
    if (msg == WM_GETMINMAXINFO) {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = MIN_WINDOW_SIZE;
        info->ptMinTrackSize.y = MIN_WINDOW_SIZE;
        return 0;
    }
    if (msg == WM_NCLBUTTONDBLCLK) {
        if (wParam == HTCAPTION && thumbMode && host != nullptr && host->cb.onCaptionDoubleClick) {
            host->cb.onCaptionDoubleClick();
        }
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_KEYMENU) {
        return 0;
    }
    if (msg == WM_MENUCHAR) {
        return MAKELRESULT(0, MNC_CLOSE);
    }
    if (host != nullptr) {
        if (auto* slot = host->findSlot(hwnd); slot != nullptr && slot->originalWndProc != nullptr) {
            return CallWindowProcW(slot->originalWndProc, hwnd, msg, wParam, lParam);
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
    } catch (...) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}
};  // struct WindowHost::Impl

WindowHost::WindowHost() : impl_(std::make_unique<Impl>()) {}
WindowHost::~WindowHost() { detachAndDestroy(); }

void WindowHost::initOwner(const Rect& initialRect, WindowHostCallbacks callbacks) {
    impl_->cb = std::move(callbacks);
    Impl::gHostRefCount++;

    HINSTANCE instance = GetModuleHandleW(nullptr);
    impl_->appIconBig = static_cast<HICON>(LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    impl_->appIconSmall = static_cast<HICON>(LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::ownerWindowProc;
    wc.hInstance = instance;
    wc.hIcon = impl_->appIconBig;
    wc.hIconSm = impl_->appIconSmall;
    wc.lpszClassName = OWNER_WINDOW_CLASS;
    RegisterClassExW(&wc);

    impl_->ownerHwnd = CreateWindowExW(
            WS_EX_APPWINDOW | WS_EX_LAYERED,
            OWNER_WINDOW_CLASS,
            L"epsydo",
            WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
            initialRect.x, initialRect.y, 1, 1,
            nullptr, nullptr, instance, impl_.get());
    if (impl_->ownerHwnd != nullptr) {
        Impl::gHwndToHost[impl_->ownerHwnd] = impl_.get();
        if (impl_->appIconBig != nullptr) {
            SendMessageW(impl_->ownerHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(impl_->appIconBig));
        }
        if (impl_->appIconSmall != nullptr) {
            SendMessageW(impl_->ownerHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(impl_->appIconSmall));
        }
        const BOOL disableTransitions = TRUE;
        DwmSetWindowAttribute(impl_->ownerHwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                &disableTransitions, sizeof(disableTransitions));
        SetLayeredWindowAttributes(impl_->ownerHwnd, 0, 0, LWA_ALPHA);
    }
}

void WindowHost::attachSlot(const int slotIndex, GLFWwindow* window) {
    if (slotIndex < 0 || slotIndex >= 2 || window == nullptr) return;
    auto& slot = impl_->slots[slotIndex];
    slot.window = window;
    slot.hwnd = glfwGetWin32Window(window);
    if (slot.hwnd == nullptr) return;

    Impl::gHwndToHost[slot.hwnd] = impl_.get();
    if (impl_->appIconBig != nullptr) {
        SendMessageW(slot.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(impl_->appIconBig));
    }
    if (impl_->appIconSmall != nullptr) {
        SendMessageW(slot.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(impl_->appIconSmall));
    }
    if (impl_->ownerHwnd != nullptr) {
        SetWindowLongPtrW(slot.hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(impl_->ownerHwnd));
        LONG_PTR exStyle = GetWindowLongPtrW(slot.hwnd, GWL_EXSTYLE);
        exStyle &= ~WS_EX_APPWINDOW;
        SetWindowLongPtrW(slot.hwnd, GWL_EXSTYLE, exStyle);
    }
    const BOOL disableTransitions = TRUE;
    DwmSetWindowAttribute(slot.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
            &disableTransitions, sizeof(disableTransitions));
    slot.originalWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(slot.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Impl::borderlessWindowProc)));
}

void WindowHost::detachAndDestroy() {
    if (!impl_) return;
    closeProgressDialog();
    if (impl_->progressFont != nullptr) {
        DeleteObject(impl_->progressFont);
        impl_->progressFont = nullptr;
    }

    impl_->closeMetadataInternal(-1);
    if (impl_->infoFont != nullptr) {
        DeleteObject(impl_->infoFont);
        impl_->infoFont = nullptr;
    }

    for (auto& slot : impl_->slots) {
        if (slot.hwnd != nullptr) {
            if (slot.originalWndProc != nullptr) {
                if (IsWindow(slot.hwnd)) {
                    SetWindowLongPtrW(slot.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(slot.originalWndProc));
                }
                slot.originalWndProc = nullptr;
            }
            Impl::gHwndToHost.erase(slot.hwnd);
        }
        slot.window = nullptr;
        slot.hwnd = nullptr;
    }
    if (impl_->ownerHwnd != nullptr) {
        Impl::gHwndToHost.erase(impl_->ownerHwnd);
        DestroyWindow(impl_->ownerHwnd);
        impl_->ownerHwnd = nullptr;
        if (--Impl::gHostRefCount <= 0) {
            Impl::gHostRefCount = 0;
            UnregisterClassW(MOVE_PROGRESS_WINDOW_CLASS, GetModuleHandleW(nullptr));
            UnregisterClassW(METADATA_WINDOW_CLASS, GetModuleHandleW(nullptr));
            UnregisterClassW(OWNER_WINDOW_CLASS, GetModuleHandleW(nullptr));
        }
    }
    if (impl_->appIconBig != nullptr) {
        DestroyIcon(impl_->appIconBig);
        impl_->appIconBig = nullptr;
    }
    if (impl_->appIconSmall != nullptr) {
        DestroyIcon(impl_->appIconSmall);
        impl_->appIconSmall = nullptr;
    }
}

void* WindowHost::nativeSwapChainHandle(GLFWwindow* window) const {
    return static_cast<void*>(hwndOf(window));
}

void WindowHost::setTitle(const std::string& utf8Title) {
    const std::wstring wTitle = utf8ToWide(utf8Title.empty() ? "epsydo" : utf8Title);
    if (impl_->ownerHwnd != nullptr) {
        SetWindowTextW(impl_->ownerHwnd, wTitle.c_str());
    }
    for (const auto& slot : impl_->slots) {
        if (slot.hwnd != nullptr) {
            SetWindowTextW(slot.hwnd, wTitle.c_str());
        }
    }
}

void WindowHost::getClientSize(const int slotIndex, int& width, int& height) const {
    width = 0;
    height = 0;
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr) {
        RECT client{};
        if (GetClientRect(hwnd, &client)) {
            width = client.right - client.left;
            height = client.bottom - client.top;
            return;
        }
    }
    if (impl_->slots[slotIndex].window != nullptr) {
        glfwGetFramebufferSize(impl_->slots[slotIndex].window, &width, &height);
    }
}

bool WindowHost::matchesWindowRect(const int slotIndex, const Rect& rect) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr) return false;
    RECT current{};
    if (!GetWindowRect(hwnd, &current)) return false;
    return current.left == rect.x && current.top == rect.y &&
           (current.right - current.left) == rect.width &&
           (current.bottom - current.top) == rect.height;
}

bool WindowHost::moveAndResizeSlot(
        const int slotIndex, const Rect& rect, const bool isHidden, bool& suppressResizeFlag) {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || matchesWindowRect(slotIndex, rect)) return false;
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;
    if (isHidden) flags |= SWP_NOREDRAW;
    suppressResizeFlag = true;
    SetWindowPos(hwnd, nullptr, rect.x, rect.y, rect.width, rect.height, flags);
    suppressResizeFlag = false;
    return true;
}

void WindowHost::applyClipRegion(const int slotIndex, const PixelRect& rect, const bool redraw) {
    if (slotIndex < 0 || slotIndex >= 2 || !rect.valid()) return;
    auto& slot = impl_->slots[slotIndex];
    if (slot.hwnd == nullptr || slot.clipRect == rect) return;
    HRGN rgn = CreateRectRgn(rect.left, rect.top, rect.right, rect.bottom);
    if (rgn != nullptr) {
        if (SetWindowRgn(slot.hwnd, rgn, redraw ? TRUE : FALSE) == 0) {
            DeleteObject(rgn);
            return;
        }
        slot.clipRect = rect;
    }
}

void WindowHost::clearClipRegion(const int slotIndex, const bool redraw) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    auto& slot = impl_->slots[slotIndex];
    if (slot.hwnd == nullptr || !slot.clipRect.valid()) return;
    SetWindowRgn(slot.hwnd, nullptr, redraw ? TRUE : FALSE);
    slot.clipRect = {};
}

bool WindowHost::hasClipRegion(const int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    return impl_->slots[slotIndex].clipRect.valid();
}

PixelRect WindowHost::clipRegion(const int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= 2) return {};
    return impl_->slots[slotIndex].clipRect;
}

void WindowHost::waitVBlank() const {
    DwmFlush();
}

void WindowHost::revealFirstWindow(const int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    impl_->currentActiveSlot = slotIndex;
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        SetWindowPos(impl_->ownerHwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    }
    auto& slot = impl_->slots[slotIndex];
    if (slot.window != nullptr) {
        glfwShowWindow(slot.window);
    }
    if (slot.hwnd != nullptr && IsWindow(slot.hwnd)) {
        ShowWindow(slot.hwnd, SW_SHOW);
        SetWindowPos(slot.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        BringWindowToTop(slot.hwnd);
        SetForegroundWindow(slot.hwnd);
        SetFocus(slot.hwnd);
        UpdateWindow(slot.hwnd);
    }
    impl_->shown = true;
}

void WindowHost::swapVisibleSlots(const int frontSlot, const int backSlot) {
    if (frontSlot < 0 || frontSlot >= 2 || backSlot < 0 || backSlot >= 2) return;
    HWND frontHwnd = impl_->slots[frontSlot].hwnd;
    HWND backHwnd = impl_->slots[backSlot].hwnd;
    DwmFlush();
    if (backHwnd != nullptr) {
        SetWindowPos(backHwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(backHwnd);
        SetFocus(backHwnd);
    }
    if (frontHwnd != nullptr) {
        ShowWindow(frontHwnd, SW_HIDE);
    }
    impl_->currentActiveSlot = backSlot;
}

void WindowHost::hideAllSlots() {
    for (int i = 0; i < 2; i++) {
        HWND hwnd = impl_->slots[i].hwnd;
        if (hwnd != nullptr && IsWindow(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
        }
    }
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        ShowWindow(impl_->ownerHwnd, SW_HIDE);
    }
    impl_->shown = false;
}

void WindowHost::focusSlot(const int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        if (IsIconic(impl_->ownerHwnd)) {
            ShowWindow(impl_->ownerHwnd, SW_RESTORE);
        }
        SetWindowPos(impl_->ownerHwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    }
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr && IsWindow(hwnd)) {
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
    }
}

void WindowHost::setRoundedCorners(const int slotIndex, const bool rounded) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd)) return;
    const DWORD pref = rounded ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
}

void WindowHost::minimizeWindow() {
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        ShowWindow(impl_->ownerHwnd, SW_MINIMIZE);
    } else if (HWND hwnd = impl_->activeHwnd(); hwnd != nullptr && IsWindow(hwnd)) {
        ShowWindow(hwnd, SW_MINIMIZE);
    }
}

bool WindowHost::isWindowFocused() const {
    return impl_->windowFocused;
}

float WindowHost::windowDpiScale(const int slotIndex) const {
    HWND hwnd = (slotIndex >= 0 && slotIndex < 2) ? impl_->slots[slotIndex].hwnd : impl_->activeHwnd();
    if (hwnd != nullptr && IsWindow(hwnd)) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        static auto getDpiFn = reinterpret_cast<GetDpiForWindowFn>(
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        if (getDpiFn != nullptr) {
            const UINT dpi = getDpiFn(hwnd);
            if (dpi >= 96 && dpi <= 480) {
                return static_cast<float>(dpi) / 96.0f;
            }
        }
    }
    return 1.0f;
}

Rect WindowHost::monitorWorkAreaForSlot(const int slotIndex) const {
    Rect out{0, 0, 1920, 1080};
    HWND hwnd = (slotIndex >= 0 && slotIndex < 2) ? impl_->slots[slotIndex].hwnd : impl_->activeHwnd();
    HMONITOR mon = (hwnd != nullptr && IsWindow(hwnd))
            ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
            : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
        out.x = mi.rcWork.left;
        out.y = mi.rcWork.top;
        out.width = mi.rcWork.right - mi.rcWork.left;
        out.height = mi.rcWork.bottom - mi.rcWork.top;
    }
    return out;
}

int WindowHost::doubleClickTimeMs() const {
    return static_cast<int>(GetDoubleClickTime());
}

void WindowHost::setContextMenuOpen(const bool open) {
    impl_->contextMenuOpen = open;
}

void WindowHost::setCursorShape(const int activeSlot, const CursorShape shape) {
    if (impl_->cursorShape == shape) return;
    impl_->cursorShape = shape;
    if (impl_->cursorHidden || impl_->contextMenuOpen) return;
    HWND hwnd = (activeSlot >= 0 && activeSlot < 2) ? impl_->slots[activeSlot].hwnd : impl_->activeHwnd();
    if (hwnd != nullptr && IsWindow(hwnd)) {
        POINT pt{};
        if (GetCursorPos(&pt) && WindowFromPoint(pt) == hwnd) {
            SetCursor(Impl::cursorHandleForShape(shape));
        }
    }
}

void WindowHost::resetCursorIdle(const int activeSlot, const bool unhide) {
    impl_->resetCursorIdle(activeSlot, unhide);
}

void WindowHost::updateCursorAutoHide(const int activeSlot, const bool allowHide) {
    HWND hwnd = (activeSlot >= 0 && activeSlot < 2) ? impl_->slots[activeSlot].hwnd : nullptr;
    if (!impl_->shown || !allowHide || impl_->contextMenuOpen || hwnd == nullptr) {
        if (impl_->cursorHidden) {
            impl_->resetCursorIdle(activeSlot, true);
        }
        return;
    }
    POINT pt{};
    GetCursorPos(&pt);
    const auto now = std::chrono::steady_clock::now();
    if (pt.x != impl_->lastCursorPos.x || pt.y != impl_->lastCursorPos.y) {
        impl_->lastCursorPos = pt;
        impl_->lastCursorMoveTime = now;
        if (impl_->cursorHidden) {
            impl_->cursorHidden = false;
            HWND target = WindowFromPoint(pt);
            if (target != nullptr) {
                PostMessageW(target, WM_SETCURSOR,
                        reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            }
        }
        return;
    }
    if (!impl_->isPointOverImageBody(hwnd, pt)) {
        if (impl_->cursorHidden) impl_->cursorHidden = false;
        impl_->lastCursorMoveTime = now;
        return;
    }
    if (!impl_->cursorHidden && (now - impl_->lastCursorMoveTime) >= CURSOR_HIDE_DELAY) {
        impl_->cursorHidden = true;
        SetCursor(nullptr);
        HWND target = WindowFromPoint(pt);
        if (target != nullptr) {
            PostMessageW(target, WM_SETCURSOR,
                    reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
    }
}

bool WindowHost::screenToClient(
        const int slotIndex, const int screenX, const int screenY, int& clientX, int& clientY) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr) return false;
    POINT pt{screenX, screenY};
    if (!ScreenToClient(hwnd, &pt)) return false;
    clientX = pt.x;
    clientY = pt.y;
    return true;
}

bool WindowHost::clientToScreen(
        const int slotIndex, const int clientX, const int clientY, int& screenX, int& screenY) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr) return false;
    POINT pt{clientX, clientY};
    if (!ClientToScreen(hwnd, &pt)) return false;
    screenX = pt.x;
    screenY = pt.y;
    return true;
}

void WindowHost::setMouseCapture(const int slotIndex, const bool capture) {
    if (!capture) {
        if (GetCapture() != nullptr) {
            ReleaseCapture();
        }
        return;
    }
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr && IsWindow(hwnd)) {
        SetCapture(hwnd);
    }
}

void WindowHost::setSlotPosition(const int slotIndex, const int x, const int y) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr && IsWindow(hwnd)) {
        SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void WindowHost::beginWindowDrag(const int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd)) return;
    if (GetCapture() != nullptr) {
        ReleaseCapture();
    }
    SendMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
}

bool WindowHost::isSlotTopmostAtScreenPoint(
        const int slotIndex, const int screenX, const int screenY) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    const POINT pt{screenX, screenY};
    HWND under = WindowFromPoint(pt);
    if (under == nullptr) return false;
    if (under == hwnd) return true;
    HWND root = GetAncestor(under, GA_ROOT);
    return root == hwnd;
}

int WindowHost::findTopmostHostAtPoint(
        const std::vector<const WindowHost*>& candidates,
        const WindowHost* excludeHost,
        const int screenX, const int screenY) {
    if (candidates.empty()) return -1;
    const POINT pt{screenX, screenY};
    for (HWND h = GetTopWindow(nullptr); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        if (excludeHost != nullptr && excludeHost->impl_) {
            const auto& ex = *excludeHost->impl_;
            if (h == ex.ownerHwnd || h == ex.slots[0].hwnd || h == ex.slots[1].hwnd) {
                continue;
            }
        }
        // Skip transparent/layered 1x1 helper/owner windows that don't visually cover anything.
        RECT rc{};
        if (!GetWindowRect(h, &rc)) continue;
        if ((rc.right - rc.left) <= 2 || (rc.bottom - rc.top) <= 2) continue;
        if (!PtInRect(&rc, pt)) continue;

        // Skip cloaked Windows 11 UWP/system windows.
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            continue;
        }

        for (size_t i = 0; i < candidates.size(); i++) {
            const WindowHost* cand = candidates[i];
            if (cand == nullptr || !cand->impl_) continue;
            if (h == cand->impl_->activeHwnd()) {
                return static_cast<int>(i);
            }
        }
        // Another application's visible window is directly under the cursor above our candidates.
        return -1;
    }
    return -1;
}

MenuAction WindowHost::showContextMenu(
        const int activeSlot, const int screenX, const int screenY, const ContextMenuState& s) {
    if (activeSlot < 0 || activeSlot >= 2) return MenuAction::None;
    HWND hwnd = impl_->slots[activeSlot].hwnd;
    if (hwnd == nullptr) return MenuAction::None;

    const UINT itemFlags = MF_STRING | (s.hasItem ? MF_ENABLED : MF_GRAYED);
    const UINT fileFlags = MF_STRING | (s.hasImage ? MF_ENABLED : MF_GRAYED);
    const UINT infoFlags = MF_STRING | (s.hasImage ? MF_ENABLED : MF_GRAYED) |
            (s.infoOpen ? MF_CHECKED : MF_UNCHECKED);
    const UINT favFlags = MF_STRING | (s.hasImage ? MF_ENABLED : MF_GRAYED) |
            (s.isFavorite ? MF_CHECKED : MF_UNCHECKED);
    const UINT folderFavFlags = MF_STRING | (s.hasFolderFavorites ? MF_ENABLED : MF_GRAYED);
    const UINT favFilterFlags = MF_STRING |
            ((s.thumbnailMode && (s.hasFolderFavorites || s.favoritesFilterActive)) ? MF_ENABLED : MF_GRAYED) |
            (s.favoritesFilterActive ? MF_CHECKED : MF_UNCHECKED);
    const UINT checkDupFlags = MF_STRING | (s.canCheckDuplicates ? MF_ENABLED : MF_GRAYED);
    const UINT thumbFlags = MF_STRING | (s.hasThumbItems ? MF_ENABLED : MF_GRAYED) |
            (s.thumbnailMode ? MF_CHECKED : MF_UNCHECKED);
    const UINT minimalFlags = MF_STRING | (s.thumbnailMode ? MF_ENABLED : MF_GRAYED) |
            (s.thumbnailMode && s.minimalMode ? MF_CHECKED : MF_UNCHECKED);
    const UINT filenamesFlags = MF_STRING | (s.thumbnailMode ? MF_ENABLED : MF_GRAYED) |
            (s.thumbnailMode && s.showFilenames ? MF_CHECKED : MF_UNCHECKED);
    const UINT parentFlags = MF_STRING | (s.hasParentFolder ? MF_ENABLED : MF_GRAYED);
    const UINT blackBgFlags = MF_STRING | (s.blackBackgroundEnabled ? MF_ENABLED : MF_GRAYED) |
            (s.blackBackgroundChecked ? MF_CHECKED : MF_UNCHECKED);
    const UINT hudFlags = MF_STRING | (s.hudPinned ? MF_CHECKED : MF_UNCHECKED);
    const UINT sizePopupFlags = MF_POPUP | (s.hasFolderImages ? MF_ENABLED : MF_GRAYED);
    const UINT transformPopupFlags = MF_POPUP | (s.canTransform ? MF_ENABLED : MF_GRAYED);
    const UINT slideshowPopupFlags = MF_POPUP | (s.hasFolderImages ? MF_ENABLED : MF_GRAYED);
    const UINT resetZoomFlags = MF_STRING | (s.isZoomed ? MF_ENABLED : MF_GRAYED);

    const UINT activeSizeCmd = (s.activeSizeMode == 1)
            ? CMD_SIZE_FULLSCREEN
            : (s.activeSizeMode == 2 ? CMD_SIZE_ACTUAL : CMD_SIZE_FIT80);
    const UINT activeSortCmd = (s.activeSortMode == 0) ? CMD_SORT_LAST_MODIFIED : CMD_SORT_NAME;
    const UINT activeIntervalCmd = (s.slideshowIntervalMs <= 2500) ? CMD_SLIDESHOW_2S
            : (s.slideshowIntervalMs <= 5000 ? CMD_SLIDESHOW_4S
            : (s.slideshowIntervalMs <= 8000 ? CMD_SLIDESHOW_6S : CMD_SLIDESHOW_10S));

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) return MenuAction::None;

    AppendMenuW(menu, itemFlags, CMD_COPY_FILENAME, L"Copy Filename");
    AppendMenuW(menu, itemFlags, CMD_COPY_PATH, L"Copy Path\tCtrl+Shift+C");
    AppendMenuW(menu, fileFlags, CMD_COPY_IMAGE, L"Copy Image\tCtrl+C");
    AppendMenuW(menu, itemFlags, CMD_OPEN_FOLDER, L"Open Folder");
    AppendMenuW(menu, itemFlags, CMD_RENAME, L"Rename...\tF2");
    AppendMenuW(menu, infoFlags, CMD_IMAGE_INFO, L"Image Info\tI");
    AppendMenuW(menu, itemFlags, CMD_DELETE, L"Delete\tD");
    AppendMenuW(menu, checkDupFlags, CMD_CHECK_DUPLICATES, L"Check for Duplicates");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, favFlags, CMD_TOGGLE_FAVORITE, L"Favorite\tSpace");
    AppendMenuW(menu, folderFavFlags, CMD_PREV_FAVORITE, L"Previous Favorite\t[");
    AppendMenuW(menu, folderFavFlags, CMD_NEXT_FAVORITE, L"Next Favorite\t]");
    AppendMenuW(menu, favFilterFlags, CMD_FAVORITES_FILTER, L"Favorites Only\tF");
    AppendMenuW(menu, folderFavFlags, CMD_MOVE_FAVORITES, L"Move Favorites\tM");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, thumbFlags, CMD_THUMBNAILS, L"Thumbnails\tT");
    AppendMenuW(menu, minimalFlags, CMD_TOGGLE_MINIMAL_MODE, L"Minimal Mode\tN");
    AppendMenuW(menu, filenamesFlags, CMD_TOGGLE_FILENAMES, L"Show Filenames\tC");
    AppendMenuW(menu, parentFlags, CMD_PARENT_FOLDER, L"Parent Folder\tBackspace");
    if (HMENU sizeMenu = CreatePopupMenu()) {
        AppendMenuW(sizeMenu, MF_STRING, CMD_SIZE_FIT80, L"Fit 80%");
        AppendMenuW(sizeMenu, MF_STRING, CMD_SIZE_FULLSCREEN, L"Fullscreen");
        AppendMenuW(sizeMenu, MF_STRING, CMD_SIZE_ACTUAL, L"Actual Size");
        AppendMenuW(sizeMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sizeMenu, resetZoomFlags, CMD_RESET_ZOOM, L"Reset Zoom\t0");
        if (!s.thumbnailMode) {
            CheckMenuRadioItem(sizeMenu, CMD_SIZE_FIT80, CMD_SIZE_ACTUAL, activeSizeCmd, MF_BYCOMMAND);
        }
        if (!AppendMenuW(menu, sizePopupFlags, reinterpret_cast<UINT_PTR>(sizeMenu), L"View Size\tF11")) {
            DestroyMenu(sizeMenu);
        }
    }
    if (HMENU transformMenu = CreatePopupMenu()) {
        AppendMenuW(transformMenu, MF_STRING, CMD_ROTATE_CW, L"Rotate 90\x00B0 CW\tR");
        AppendMenuW(transformMenu, MF_STRING, CMD_ROTATE_CCW, L"Rotate 90\x00B0 CCW\tShift+R");
        AppendMenuW(transformMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(transformMenu, MF_STRING, CMD_FLIP_H, L"Flip Horizontal\tH");
        AppendMenuW(transformMenu, MF_STRING, CMD_FLIP_V, L"Flip Vertical\tV");
        if (!AppendMenuW(menu, transformPopupFlags, reinterpret_cast<UINT_PTR>(transformMenu), L"Transform")) {
            DestroyMenu(transformMenu);
        }
    }
    if (s.isAnimated && !s.thumbnailMode) {
        AppendMenuW(menu, MF_STRING, CMD_ANIM_PLAY_PAUSE,
                s.animPaused ? L"Resume Animation\tK" : L"Pause Animation\tK");
    }
    if (HMENU slideMenu = CreatePopupMenu()) {
        AppendMenuW(slideMenu, MF_STRING | (s.slideshowActive ? MF_CHECKED : MF_UNCHECKED),
                CMD_SLIDESHOW_TOGGLE, s.slideshowActive ? L"Stop Slideshow\tP" : L"Start Slideshow\tP");
        AppendMenuW(slideMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(slideMenu, MF_STRING, CMD_SLIDESHOW_2S, L"2 Seconds");
        AppendMenuW(slideMenu, MF_STRING, CMD_SLIDESHOW_4S, L"4 Seconds");
        AppendMenuW(slideMenu, MF_STRING, CMD_SLIDESHOW_6S, L"6 Seconds");
        AppendMenuW(slideMenu, MF_STRING, CMD_SLIDESHOW_10S, L"10 Seconds");
        CheckMenuRadioItem(slideMenu, CMD_SLIDESHOW_2S, CMD_SLIDESHOW_10S, activeIntervalCmd, MF_BYCOMMAND);
        AppendMenuW(slideMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(slideMenu, MF_STRING | (s.slideshowShuffle ? MF_CHECKED : MF_UNCHECKED),
                CMD_SLIDESHOW_SHUFFLE, L"Shuffle");
        if (!AppendMenuW(menu, slideshowPopupFlags, reinterpret_cast<UINT_PTR>(slideMenu), L"Slideshow\tP")) {
            DestroyMenu(slideMenu);
        }
    }
    AppendMenuW(menu, blackBgFlags, CMD_BLACK_BACKGROUND, L"Black Background\tB");
    AppendMenuW(menu, hudFlags, CMD_TOGGLE_HUD, L"Status Overlay\tTab");
    if (HMENU sortMenu = CreatePopupMenu()) {
        AppendMenuW(sortMenu, MF_STRING, CMD_SORT_LAST_MODIFIED, L"Last Modified");
        AppendMenuW(sortMenu, MF_STRING, CMD_SORT_NAME, L"Name");
        CheckMenuRadioItem(sortMenu, CMD_SORT_LAST_MODIFIED, CMD_SORT_NAME, activeSortCmd, MF_BYCOMMAND);
        if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu), L"Sort\tS")) {
            DestroyMenu(sortMenu);
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_QUIT, L"Quit\tAlt+F4");

    impl_->contextMenuOpen = true;
    impl_->resetCursorIdle(activeSlot, true);
    SetForegroundWindow(hwnd);
    const UINT chosen = static_cast<UINT>(TrackPopupMenu(
            menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
            screenX, screenY, 0, hwnd, nullptr));
    DestroyMenu(menu);
    impl_->contextMenuOpen = false;
    impl_->resetCursorIdle(activeSlot, true);

    switch (chosen) {
        case CMD_COPY_FILENAME: return MenuAction::CopyFilename;
        case CMD_COPY_PATH: return MenuAction::CopyPath;
        case CMD_COPY_IMAGE: return MenuAction::CopyImage;
        case CMD_OPEN_FOLDER: return MenuAction::OpenFolder;
        case CMD_RENAME: return MenuAction::Rename;
        case CMD_IMAGE_INFO: return MenuAction::ImageInfo;
        case CMD_DELETE: return MenuAction::Delete;
        case CMD_CHECK_DUPLICATES: return MenuAction::CheckDuplicates;
        case CMD_TOGGLE_FAVORITE: return MenuAction::ToggleFavorite;
        case CMD_PREV_FAVORITE: return MenuAction::PrevFavorite;
        case CMD_NEXT_FAVORITE: return MenuAction::NextFavorite;
        case CMD_FAVORITES_FILTER: return MenuAction::FavoritesFilter;
        case CMD_MOVE_FAVORITES: return MenuAction::MoveFavorites;
        case CMD_THUMBNAILS: return MenuAction::Thumbnails;
        case CMD_TOGGLE_MINIMAL_MODE: return MenuAction::ToggleMinimalMode;
        case CMD_TOGGLE_FILENAMES: return MenuAction::ToggleFilenames;
        case CMD_PARENT_FOLDER: return MenuAction::ParentFolder;
        case CMD_SIZE_FIT80: return MenuAction::SizeFit80;
        case CMD_SIZE_FULLSCREEN: return MenuAction::SizeFullscreen;
        case CMD_SIZE_ACTUAL: return MenuAction::SizeActual;
        case CMD_RESET_ZOOM: return MenuAction::ResetZoom;
        case CMD_ROTATE_CW: return MenuAction::RotateCW;
        case CMD_ROTATE_CCW: return MenuAction::RotateCCW;
        case CMD_FLIP_H: return MenuAction::FlipHorizontal;
        case CMD_FLIP_V: return MenuAction::FlipVertical;
        case CMD_BLACK_BACKGROUND: return MenuAction::BlackBackground;
        case CMD_TOGGLE_HUD: return MenuAction::ToggleHud;
        case CMD_ANIM_PLAY_PAUSE: return MenuAction::AnimPlayPause;
        case CMD_SLIDESHOW_TOGGLE: return MenuAction::SlideshowToggle;
        case CMD_SLIDESHOW_2S: return MenuAction::SlideshowInterval2s;
        case CMD_SLIDESHOW_4S: return MenuAction::SlideshowInterval4s;
        case CMD_SLIDESHOW_6S: return MenuAction::SlideshowInterval6s;
        case CMD_SLIDESHOW_10S: return MenuAction::SlideshowInterval10s;
        case CMD_SLIDESHOW_SHUFFLE: return MenuAction::SlideshowShuffle;
        case CMD_SORT_LAST_MODIFIED: return MenuAction::SortLastModified;
        case CMD_SORT_NAME: return MenuAction::SortName;
        case CMD_QUIT: return MenuAction::Quit;
        default: return MenuAction::None;
    }
}

bool WindowHost::isMetadataWindowOpen() const {
    return impl_->infoHwnd != nullptr;
}

void WindowHost::openMetadataWindow(
        const Rect& monitorRect, const std::string& title, const std::string& text) {
    if (impl_->infoHwnd != nullptr) {
        updateMetadataWindow(title, text);
        SetForegroundWindow(impl_->infoHwnd);
        SetFocus(impl_->infoEditHwnd != nullptr ? impl_->infoEditHwnd : impl_->infoHwnd);
        return;
    }

    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::metadataWindowProc;
    wc.hInstance = instance;
    wc.hIcon = impl_->appIconBig;
    wc.hIconSm = impl_->appIconSmall;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = METADATA_WINDOW_CLASS;
    RegisterClassExW(&wc);

    impl_->infoDarkMode = isSystemDarkMode();

    int winX = CW_USEDEFAULT;
    int winY = CW_USEDEFAULT;
    int winW = 1024;
    int winH = 768;
    if (impl_->hasInfoSavedRect) {
        winX = impl_->infoSavedRect.left;
        winY = impl_->infoSavedRect.top;
        winW = std::max(320, static_cast<int>(impl_->infoSavedRect.right - impl_->infoSavedRect.left));
        winH = std::max(240, static_cast<int>(impl_->infoSavedRect.bottom - impl_->infoSavedRect.top));
    } else {
        winW = std::min(winW, std::max(320, monitorRect.width - 40));
        winH = std::min(winH, std::max(240, monitorRect.height - 40));
        winX = monitorRect.x + (monitorRect.width - winW) / 2;
        winY = monitorRect.y + (monitorRect.height - winH) / 2;
    }

    impl_->infoHwnd = CreateWindowExW(
            0, METADATA_WINDOW_CLASS, L"Image Info", WS_OVERLAPPEDWINDOW,
            winX, winY, winW, winH, impl_->ownerHwnd, nullptr, instance, impl_.get());
    if (impl_->infoHwnd == nullptr) return;
    Impl::gHwndToHost[impl_->infoHwnd] = impl_.get();

    applyImmersiveDarkTitleBar(impl_->infoHwnd, impl_->infoDarkMode);
    if (impl_->appIconBig != nullptr) {
        SendMessageW(impl_->infoHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(impl_->appIconBig));
    }
    if (impl_->appIconSmall != nullptr) {
        SendMessageW(impl_->infoHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(impl_->appIconSmall));
    }

    RECT client{};
    GetClientRect(impl_->infoHwnd, &client);
    impl_->infoEditHwnd = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, client.right - client.left, client.bottom - client.top,
            impl_->infoHwnd, nullptr, instance, nullptr);

    if (impl_->infoEditHwnd != nullptr) {
        if (impl_->infoFont == nullptr) {
            HDC hdc = GetDC(impl_->infoHwnd);
            const int dpi = hdc != nullptr ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
            if (hdc != nullptr) ReleaseDC(impl_->infoHwnd, hdc);
            impl_->infoFont = CreateFontW(
                    -MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        }
        if (impl_->infoFont != nullptr) {
            SendMessageW(impl_->infoEditHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(impl_->infoFont), TRUE);
        }
        SendMessageW(impl_->infoEditHwnd, EM_SETLIMITTEXT, 0, 0);
        SendMessageW(impl_->infoEditHwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(10, 10));
        impl_->originalInfoEditProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(impl_->infoEditHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Impl::metadataEditProc)));
        Impl::gHwndToHost[impl_->infoEditHwnd] = impl_.get();
    }

    updateMetadataWindow(title, text);
    impl_->resetCursorIdle(impl_->currentActiveSlot, true);
    ShowWindow(impl_->infoHwnd, SW_SHOWNORMAL);
    UpdateWindow(impl_->infoHwnd);
    if (impl_->infoEditHwnd != nullptr) {
        SetFocus(impl_->infoEditHwnd);
    }
}

void WindowHost::updateMetadataWindow(const std::string& title, const std::string& text) {
    if (impl_->infoHwnd == nullptr || impl_->infoEditHwnd == nullptr) return;
    const std::wstring wTitle = utf8ToWide(title);
    const std::wstring wText = utf8ToWide(toPlatformLineEndings(text));
    SetWindowTextW(impl_->infoHwnd, wTitle.c_str());
    SetWindowTextW(impl_->infoEditHwnd, wText.c_str());
    SendMessageW(impl_->infoEditHwnd, EM_SETSEL, 0, 0);
}

void WindowHost::closeMetadataWindow(const int activeSlotToFocus) {
    impl_->closeMetadataInternal(activeSlotToFocus);
}

void WindowHost::openProgressDialog(
        const Rect& monitorRect, const std::string& title, const size_t totalSteps,
        std::atomic<bool>& cancelFlag) {
    closeProgressDialog();
    impl_->progressCancelFlag = &cancelFlag;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&icc);

    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::progressWindowProc;
    wc.hInstance = instance;
    wc.hIcon = impl_->appIconBig;
    wc.hIconSm = impl_->appIconSmall;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = MOVE_PROGRESS_WINDOW_CLASS;
    RegisterClassExW(&wc);

    constexpr int DLG_W = 460;
    constexpr int DLG_H = 152;
    const int dlgX = monitorRect.x + (monitorRect.width - DLG_W) / 2;
    const int dlgY = monitorRect.y + (monitorRect.height - DLG_H) / 2;
    const std::wstring wTitle = utf8ToWide(title.empty() ? "Working..." : title);

    impl_->progressHwnd = CreateWindowExW(
            WS_EX_DLGMODALFRAME, MOVE_PROGRESS_WINDOW_CLASS, wTitle.c_str(),
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            dlgX, dlgY, DLG_W, DLG_H, impl_->ownerHwnd, nullptr, instance, impl_.get());
    if (impl_->progressHwnd == nullptr) return;
    Impl::gHwndToHost[impl_->progressHwnd] = impl_.get();

    if (impl_->appIconBig != nullptr) {
        SendMessageW(impl_->progressHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(impl_->appIconBig));
    }
    if (impl_->appIconSmall != nullptr) {
        SendMessageW(impl_->progressHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(impl_->appIconSmall));
    }
    if (impl_->progressFont == nullptr) {
        HDC hdc = GetDC(impl_->progressHwnd);
        const int dpi = hdc != nullptr ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
        if (hdc != nullptr) ReleaseDC(impl_->progressHwnd, hdc);
        impl_->progressFont = CreateFontW(
                -MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }

    RECT client{};
    GetClientRect(impl_->progressHwnd, &client);
    const int cw = client.right - client.left;
    const int pad = 16;

    impl_->progressLabel = CreateWindowExW(
            0, L"STATIC", L"Preparing...",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
            pad, 16, cw - pad * 2, 20,
            impl_->progressHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_MOVE_PROGRESS_LABEL)),
            instance, nullptr);

    impl_->progressBar = CreateWindowExW(
            0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE,
            pad, 44, cw - pad * 2, 22,
            impl_->progressHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_MOVE_PROGRESS_BAR)),
            instance, nullptr);

    constexpr int BTN_W = 96;
    constexpr int BTN_H = 28;
    impl_->progressCancelBtn = CreateWindowExW(
            0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            cw - pad - BTN_W, 78, BTN_W, BTN_H,
            impl_->progressHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_MOVE_PROGRESS_CANCEL)),
            instance, nullptr);

    if (impl_->progressFont != nullptr) {
        if (impl_->progressLabel != nullptr) {
            SendMessageW(impl_->progressLabel, WM_SETFONT, reinterpret_cast<WPARAM>(impl_->progressFont), TRUE);
        }
        if (impl_->progressCancelBtn != nullptr) {
            SendMessageW(impl_->progressCancelBtn, WM_SETFONT, reinterpret_cast<WPARAM>(impl_->progressFont), TRUE);
        }
    }

    if (impl_->progressBar != nullptr) {
        const int maxRange = static_cast<int>(std::max<size_t>(1, totalSteps) * 1000u);
        SendMessageW(impl_->progressBar, PBM_SETRANGE32, 0, static_cast<LPARAM>(maxRange));
        SendMessageW(impl_->progressBar, PBM_SETPOS, 0, 0);
    }

    ShowWindow(impl_->progressHwnd, SW_SHOWNORMAL);
    UpdateWindow(impl_->progressHwnd);
    SetForegroundWindow(impl_->progressHwnd);
    if (impl_->progressCancelBtn != nullptr) {
        SetFocus(impl_->progressCancelBtn);
    }
}

void WindowHost::updateProgressDialog(const std::string& statusText, const int pos0ToTotalTimes1000) {
    if (impl_->progressHwnd == nullptr) return;
    if (!statusText.empty() && impl_->progressLabel != nullptr &&
        (impl_->progressCancelFlag == nullptr || !impl_->progressCancelFlag->load(std::memory_order_relaxed))) {
        const std::wstring wStatus = utf8ToWide(statusText);
        SetWindowTextW(impl_->progressLabel, wStatus.c_str());
    }
    if (impl_->progressBar != nullptr && pos0ToTotalTimes1000 >= 0) {
        SendMessageW(impl_->progressBar, PBM_SETPOS, static_cast<WPARAM>(pos0ToTotalTimes1000), 0);
    }
}

void WindowHost::bringProgressDialogToFront() {
    if (impl_->progressHwnd != nullptr) {
        SetWindowPos(impl_->progressHwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void WindowHost::closeProgressDialog() {
    if (impl_->progressHwnd == nullptr) return;
    Impl::gHwndToHost.erase(impl_->progressHwnd);
    HWND toDestroy = impl_->progressHwnd;
    impl_->progressHwnd = nullptr;
    impl_->progressLabel = nullptr;
    impl_->progressBar = nullptr;
    impl_->progressCancelBtn = nullptr;
    impl_->progressCancelFlag = nullptr;
    DestroyWindow(toDestroy);
}

void WindowHost::pumpDialogEvents(const int waitMs) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            impl_->requestCancelProgress();
            continue;
        }
        if (impl_->progressHwnd != nullptr && IsDialogMessageW(impl_->progressHwnd, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (waitMs > 0) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(waitMs), QS_ALLINPUT);
    }
}

namespace {

struct ChimeNote {
    double startSec = 0.0;
    double freqStartHz = 587.33;
    double freqEndHz = 587.33;
    double glideSec = 0.012;
    double attackSec = 0.006;
    double decayTauSec = 0.055;
    double gain = 0.11;
};

std::vector<uint8_t> buildToastChimeWav(const std::vector<ChimeNote>& notes, const double totalSec) {
    constexpr uint32_t sampleRate = 44100u;
    constexpr uint16_t channels = 1u;
    constexpr uint16_t bitsPerSample = 16u;
    constexpr double TWO_PI = 6.28318530717958647692;
    constexpr double PI = 3.14159265358979323846;

    const uint32_t numSamples = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(totalSec * sampleRate)));
    const uint32_t dataBytes = numSamples * channels * (bitsPerSample / 8u);
    const uint32_t riffSize = 36u + dataBytes;

    std::vector<uint8_t> wav;
    wav.reserve(44u + dataBytes);
    auto pushU16 = [&](const uint16_t v) {
        wav.push_back(static_cast<uint8_t>(v & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    };
    auto pushU32 = [&](const uint32_t v) {
        wav.push_back(static_cast<uint8_t>(v & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    };

    // Standard 44-byte PCM WAV header.
    const char* riff = "RIFF";
    wav.insert(wav.end(), riff, riff + 4);
    pushU32(riffSize);
    const char* wavefmt = "WAVEfmt ";
    wav.insert(wav.end(), wavefmt, wavefmt + 8);
    pushU32(16u);
    pushU16(1u);  // PCM
    pushU16(channels);
    pushU32(sampleRate);
    pushU32(sampleRate * channels * (bitsPerSample / 8u));
    pushU16(static_cast<uint16_t>(channels * (bitsPerSample / 8u)));
    pushU16(bitsPerSample);
    const char* dataTag = "data";
    wav.insert(wav.end(), dataTag, dataTag + 4);
    pushU32(dataBytes);

    std::vector<double> mix(numSamples, 0.0);
    for (const ChimeNote& n : notes) {
        double phase = 0.0;
        const uint32_t startIdx = static_cast<uint32_t>(std::max(0.0, n.startSec * sampleRate));
        for (uint32_t i = startIdx; i < numSamples; i++) {
            const double t = static_cast<double>(i - startIdx) / static_cast<double>(sampleRate);
            const double glideT = (n.glideSec > 1e-6) ? std::min(1.0, t / n.glideSec) : 1.0;
            const double smoothGlide = glideT * glideT * (3.0 - 2.0 * glideT);
            const double freq = n.freqStartHz + (n.freqEndHz - n.freqStartHz) * smoothGlide;
            phase += TWO_PI * freq / static_cast<double>(sampleRate);

            const double atk = (t < n.attackSec)
                    ? (0.5 * (1.0 - std::cos(PI * t / n.attackSec)))
                    : 1.0;
            const double env1 = atk * std::exp(-t / n.decayTauSec);
            const double env2 = atk * std::exp(-t / (n.decayTauSec * 0.44));
            const double env3 = atk * std::exp(-t / (n.decayTauSec * 0.24));
            const double sample =
                    0.85 * env1 * std::sin(phase) +
                    0.12 * env2 * std::sin(2.0 * phase) +
                    0.03 * env3 * std::sin(3.0 * phase);
            mix[i] += n.gain * sample;
        }
    }

    // Gentle 16ms tail fade-out so the clip always ends smoothly at zero with no click.
    const uint32_t tailSamples = std::min<uint32_t>(numSamples, static_cast<uint32_t>(0.016 * sampleRate));
    for (uint32_t i = 0; i < numSamples; i++) {
        double v = mix[i];
        if (i + tailSamples >= numSamples && tailSamples > 0) {
            const double rem = static_cast<double>(numSamples - 1u - i) / static_cast<double>(tailSamples);
            v *= 0.5 * (1.0 - std::cos(PI * rem));
        }
        v = std::clamp(v, -0.95, 0.95);
        const auto pcm = static_cast<int16_t>(std::lround(v * 32767.0));
        pushU16(static_cast<uint16_t>(pcm));
    }
    return wav;
}

}  // namespace

void playToastSound(const ToastSoundKind kind) {
    // Pre-synthesize all 5 warm, quiet chimes once so playback is instant and zero-allocation.
    static const std::array<std::vector<uint8_t>, 5> kChimes = {
        // Info: single soft warm droplet (D5 with gentle micro-rise)
        buildToastChimeWav({
            {0.000, 540.0, 587.33, 0.014, 0.006, 0.048, 0.11},
        }, 0.175),
        // Positive: soft warm ascending major third (C5 -> E5)
        buildToastChimeWav({
            {0.000, 523.25, 523.25, 0.008, 0.006, 0.052, 0.095},
            {0.055, 659.25, 659.25, 0.008, 0.006, 0.064, 0.11},
        }, 0.245),
        // Warning: gentle soft muted two-tone step (C5 -> Bb4)
        buildToastChimeWav({
            {0.000, 523.25, 523.25, 0.008, 0.006, 0.048, 0.10},
            {0.065, 466.16, 466.16, 0.008, 0.006, 0.058, 0.10},
        }, 0.235),
        // Danger: calm muted low wooden two-tone (G4 -> E4, non-jarring)
        buildToastChimeWav({
            {0.000, 392.00, 392.00, 0.008, 0.007, 0.054, 0.11},
            {0.070, 329.63, 329.63, 0.008, 0.007, 0.066, 0.11},
        }, 0.255),
        // Custom: airy soft fifth chime (D5 -> G5)
        buildToastChimeWav({
            {0.000, 587.33, 587.33, 0.008, 0.006, 0.052, 0.095},
            {0.050, 783.99, 783.99, 0.008, 0.006, 0.065, 0.105},
        }, 0.245),
    };

    // Debounce rapid-fire toasts (e.g., scrolling zoom/thumbnail size) so audio never rattles.
    static auto lastPlay = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (lastPlay.time_since_epoch().count() != 0 &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPlay).count() < 260) {
        return;
    }
    lastPlay = now;

    size_t idx = 0;
    switch (kind) {
        case ToastSoundKind::Info: idx = 0; break;
        case ToastSoundKind::Positive: idx = 1; break;
        case ToastSoundKind::Warning: idx = 2; break;
        case ToastSoundKind::Danger: idx = 3; break;
        case ToastSoundKind::Custom: idx = 4; break;
    }
    const auto& wav = kChimes[idx];
    if (!wav.empty()) {
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    }
}

}  // namespace platform
