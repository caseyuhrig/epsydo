#include "core/logging.hpp"

#include "core/file_utils.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <fstream>
#include <mutex>
#include <sstream>

namespace app_log {

namespace {

constexpr char LOG_FILENAME[] = "epsydo.log";
constexpr char PREV_LOG_FILENAME[] = "epsydo.prev.log";
constexpr uintmax_t MAX_LOG_FILE_BYTES = 2 * 1024 * 1024;
constexpr size_t RECENT_LOG_RING_LIMIT = 80;

const char* logLevelLabel(const LogLevel level) {
    switch (level) {
        case LogLevel::Info: return "INFO";
        case LogLevel::Warn: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
    }
    return "INFO";
}

std::mutex gLogMutex;
std::deque<std::string> gRecentLogLines;
std::atomic_flag gFatalReported = ATOMIC_FLAG_INIT;

std::ofstream& openAppLogStreamLocked() {
    static bool initialized = false;
    static std::ofstream file;
    if (!initialized) {
        initialized = true;
        const std::filesystem::path logPath = logFilePath();
        std::error_code ec;
        if (std::filesystem::exists(logPath, ec) && !ec) {
            const uintmax_t sz = std::filesystem::file_size(logPath, ec);
            if (!ec && sz >= MAX_LOG_FILE_BYTES) {
                const std::filesystem::path prevPath = prevLogFilePath();
                std::filesystem::remove(prevPath, ec);
                ec.clear();
                std::filesystem::rename(logPath, prevPath, ec);
            }
        }
        file.open(logPath, std::ios::app);
    }
    return file;
}

void onTerminate() {
    const std::exception_ptr current = std::current_exception();
    if (current) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            reportFatalException(error.what(), "std::terminate (std::exception)");
            std::_Exit(1);
        } catch (...) {
            reportFatalException("Uncaught non-standard C++ exception", "std::terminate");
            std::_Exit(1);
        }
    }
    reportFatalException("Unhandled termination", "std::terminate");
    std::_Exit(1);
}

}  // namespace

std::filesystem::path logFilePath() {
    return platform::epsydoLogDir() / LOG_FILENAME;
}

std::filesystem::path prevLogFilePath() {
    return platform::epsydoLogDir() / PREV_LOG_FILENAME;
}

std::filesystem::path stderrLogPath() {
    static const std::filesystem::path path =
            platform::epsydoLogDir() / ("epsydo_stderr_pid" + std::to_string(platform::currentProcessId()) + ".log");
    return path;
}

void initLogging() {
    platform::installCrashHandlers(stderrLogPath(), platform::epsydoLogDir(), reportFatalCrash);
    std::set_terminate(onTerminate);
}

void shutdownLogging() {
    flushCapturedStderrToLog();
}

void logLine(const LogLevel level, const std::string& message) {
    const std::string formatted = "[" + platform::formatLocalTimestamp(false) + "] [pid:"
            + std::to_string(platform::currentProcessId()) + " tid:"
            + std::to_string(platform::currentThreadId()) + "] ["
            + logLevelLabel(level) + "] " + message;

    const std::lock_guard<std::mutex> lock(gLogMutex);
    gRecentLogLines.push_back(formatted);
    while (gRecentLogLines.size() > RECENT_LOG_RING_LIMIT) {
        gRecentLogLines.pop_front();
    }
    std::ofstream& file = openAppLogStreamLocked();
    if (file) {
        file << formatted << std::endl;
    }
}

void logInfo(const std::string& line) {
    logLine(LogLevel::Info, line);
}

void logWarn(const std::string& line) {
    logLine(LogLevel::Warn, line);
}

void logError(const std::string& line) {
    logLine(LogLevel::Error, line);
}

void logFatal(const std::string& line) {
    logLine(LogLevel::Fatal, line);
}

std::vector<std::string> snapshotRecentLogLines() {
    const std::lock_guard<std::mutex> lock(gLogMutex);
    return std::vector<std::string>(gRecentLogLines.begin(), gRecentLogLines.end());
}

void logMultilineBlock(const LogLevel level, const std::string& header, const std::string& body) {
    logLine(level, header);
    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            logLine(level, "  " + line);
        }
    }
}

void flushCapturedStderrToLog() {
    const std::string captured = platform::finishStderrCapture(stderrLogPath());
    if (!captured.empty()) {
        logMultilineBlock(LogLevel::Warn, "Captured stderr output:", captured);
    }
}

std::filesystem::path writeCrashReport(
        const platform::CrashContext& ctx,
        const std::string& capturedStderr,
        const std::vector<std::string>& breadcrumbs) {
    const std::filesystem::path dir = platform::epsydoLogDir();
    std::string stem;
    if (!ctx.dumpPath.empty()) {
        stem = ctx.dumpPath.stem().string();
    } else {
        stem = "crash-" + platform::formatLocalTimestamp(true)
                + "-pid" + std::to_string(platform::currentProcessId());
    }
    const std::filesystem::path reportPath = dir / (stem + ".log");
    std::ofstream out(reportPath, std::ios::trunc);
    if (!out) return {};

    out << "epsydo crash report\n";
    out << "===================\n";
    out << "Timestamp: " << platform::formatLocalTimestamp(false) << "\n";
    out << "Build: " << __DATE__ << " " << __TIME__ << "\n";
    out << "Process ID: " << platform::currentProcessId() << "\n";
    out << "Thread ID: " << platform::currentThreadId() << "\n";
    out << "Reason: " << ctx.reason << "\n";
    if (!ctx.dumpPath.empty()) {
        out << "Minidump: " << file_utils::utf8FromPath(ctx.dumpPath) << "\n";
    }
    out << "\n";
    if (!ctx.details.empty()) {
        out << "--- Crash Details ---\n" << ctx.details;
        if (ctx.details.back() != '\n') out << "\n";
        out << "\n";
    }
    if (!capturedStderr.empty()) {
        out << "--- Captured stderr ---\n" << capturedStderr << "\n\n";
    }
    if (!breadcrumbs.empty()) {
        out << "--- Recent Log Breadcrumbs ---\n";
        for (const std::string& line : breadcrumbs) {
            out << line << "\n";
        }
    }
    out.flush();
    return reportPath;
}

void reportFatalCrash(const platform::CrashContext& rawCtx) {
    if (gFatalReported.test_and_set()) return;

    platform::CrashContext ctx = rawCtx;
    const std::string capturedStderr = platform::readCapturedStderr(stderrLogPath());
    if (ctx.reason.empty()) {
        ctx.reason = !capturedStderr.empty() ? capturedStderr : "Fatal error";
    }

    const std::vector<std::string> breadcrumbs = snapshotRecentLogLines();
    const std::filesystem::path reportPath = writeCrashReport(ctx, capturedStderr, breadcrumbs);

    logFatal("Stopped: " + ctx.reason);
    if (!ctx.details.empty()) {
        logMultilineBlock(LogLevel::Fatal, "Crash details:", ctx.details);
    }
    if (!capturedStderr.empty() && capturedStderr != ctx.reason) {
        logMultilineBlock(LogLevel::Fatal, "Captured stderr:", capturedStderr);
    }
    if (!reportPath.empty()) {
        logFatal("Crash report saved to: " + file_utils::utf8FromPath(reportPath));
    }
    if (!ctx.dumpPath.empty()) {
        logFatal("Crash minidump saved to: " + file_utils::utf8FromPath(ctx.dumpPath));
    }

    std::string uiMessage = ctx.reason;
    if (!capturedStderr.empty() && uiMessage.find(capturedStderr) == std::string::npos) {
        uiMessage += "\n\n" + capturedStderr;
    }
    if (!reportPath.empty()) {
        uiMessage += "\n\nCrash log: " + file_utils::utf8FromPath(reportPath);
    }
    if (!ctx.dumpPath.empty()) {
        uiMessage += "\nMinidump: " + file_utils::utf8FromPath(ctx.dumpPath);
    }

    const bool wroteConsole = platform::writeConsole("\nepsydo stopped:\n" + uiMessage);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo stopped", uiMessage, true);
    }
}

void reportFatalException(const char* rawMessage, const char* sourceTag) {
    platform::CrashContext ctx;
    const std::string baseName = "crash-" + platform::formatLocalTimestamp(true)
            + "-pid" + std::to_string(platform::currentProcessId());
    ctx.reason = (rawMessage != nullptr && *rawMessage != '\0') ? rawMessage : "";
    std::ostringstream details;
    details << "Source: " << (sourceTag != nullptr ? sourceTag : "Exception") << "\n";
    details << "Process ID: " << platform::currentProcessId() << "\n";
    details << "Thread ID: " << platform::currentThreadId() << "\n";
    details << "Stack trace:\n" << platform::captureCurrentStackTrace(2);
    ctx.details = details.str();
    ctx.dumpPath = platform::writeCrashMiniDump(platform::epsydoLogDir(), baseName);
    reportFatalCrash(ctx);
}

}  // namespace app_log
