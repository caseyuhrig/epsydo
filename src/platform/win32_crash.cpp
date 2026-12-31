#include "platform/platform.hpp"
#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"

#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace platform {

namespace {

void (*gFatalCrashCallback)(const CrashContext&) = nullptr;
std::filesystem::path gCrashDir;
std::atomic_flag gCrashHandlerEntered = ATOMIC_FLAG_INIT;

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
            modName = win32_internal::wideToUtf8(std::filesystem::path(modPath).filename().wstring());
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
                    modPrefix = win32_internal::wideToUtf8(std::filesystem::path(modPath).filename().wstring()) + "!";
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
    win32_internal::UniqueHandle file(CreateFileW(
            dumpPath.c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr));
    if (!file) {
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
            file.get(),
            dumpType,
            exInfoPtr,
            nullptr,
            nullptr);
    file.reset();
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
    const std::string baseName = "crash-" + formatLocalTimestamp(true) +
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
    const std::string baseName = "crash-" + formatLocalTimestamp(true) +
            "-pid" + std::to_string(GetCurrentProcessId());
    ctx.reason = "CRT invalid parameter error";
    std::ostringstream details;
    details << "Process ID: " << GetCurrentProcessId() << "\n";
    details << "Thread ID: " << GetCurrentThreadId() << "\n";
    if (expression != nullptr && *expression != L'\0') {
        details << "Expression: " << win32_internal::wideToUtf8(expression) << "\n";
    }
    if (function != nullptr && *function != L'\0') {
        details << "Function: " << win32_internal::wideToUtf8(function) << "\n";
    }
    if (file != nullptr && *file != L'\0') {
        details << "Location: " << win32_internal::wideToUtf8(file) << ":" << line << "\n";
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
    const std::string baseName = "crash-" + formatLocalTimestamp(true) +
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
    const std::string baseName = "crash-" + formatLocalTimestamp(true) +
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

    const std::string baseName = "crash-" + formatLocalTimestamp(true) +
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

}  // namespace

void installCrashHandlers(
        const std::filesystem::path& stderrLogPath,
        const std::filesystem::path& crashDir,
        void (*onFatalCrash)(const CrashContext&)) {
    gCrashDir = crashDir;
    gFatalCrashCallback = onFatalCrash;
    if (!win32_internal::hasInheritedStderr() && !stderrLogPath.empty()) {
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
    if (win32_internal::hasInheritedStderr() || stderrLogPath.empty()) return "";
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
    if (win32_internal::hasInheritedStderr() || stderrLogPath.empty()) return "";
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

}  // namespace platform
