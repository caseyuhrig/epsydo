#pragma once

#include "platform/platform.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace app_log {

enum class LogLevel {
    Info,
    Warn,
    Error,
    Fatal,
};

std::filesystem::path logFilePath();
std::filesystem::path prevLogFilePath();
std::filesystem::path stderrLogPath();

// Installs platform crash handlers, stderr capture, and std::terminate handler.
void initLogging();

// Flushes any captured stderr output into the application log.
void shutdownLogging();

void logLine(LogLevel level, const std::string& message);
void logInfo(const std::string& line);
void logWarn(const std::string& line);
void logError(const std::string& line);
void logFatal(const std::string& line);
void logMultilineBlock(LogLevel level, const std::string& header, const std::string& body);

std::vector<std::string> snapshotRecentLogLines();
void flushCapturedStderrToLog();

std::filesystem::path writeCrashReport(
        const platform::CrashContext& ctx,
        const std::string& capturedStderr,
        const std::vector<std::string>& breadcrumbs);

void reportFatalCrash(const platform::CrashContext& rawCtx);
void reportFatalException(const char* rawMessage, const char* sourceTag = "Exception");

}  // namespace app_log
