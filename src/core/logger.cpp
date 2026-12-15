#include "core/logger.h"

#include <Windows.h>
#include <cstdio>
#include <ctime>
#include <vector>

namespace rdr2mod {

namespace {

const char* LevelToString(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO ";
}

} // namespace

Logger& Logger::Instance() {
    static Logger instance;
    return instance;
}

Logger::~Logger() {
    Shutdown();
}

void Logger::Init(const std::wstring& logPath, LogLevel minLevel) {
    std::lock_guard<std::mutex> lock(mutex_);
    minLevel_ = minLevel;
    if (file_.is_open()) {
        file_.close();
    }
    file_.open(logPath, std::ios::out | std::ios::trunc);
    initialized_ = file_.is_open();
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_.is_open()) {
        file_.flush();
        file_.close();
    }
    initialized_ = false;
}

void Logger::SetMinLevel(LogLevel minLevel) {
    std::lock_guard<std::mutex> lock(mutex_);
    minLevel_ = minLevel;
}

void Logger::Log(LogLevel level, const char* fmt, ...) {
    if (level < minLevel_) {
        return;
    }

    va_list args;
    va_start(args, fmt);
    va_list argsCopy;
    va_copy(argsCopy, args);
    const int required = std::vsnprintf(nullptr, 0, fmt, args);
    va_end(args);

    if (required < 0) {
        va_end(argsCopy);
        return;
    }

    std::vector<char> buffer(static_cast<size_t>(required) + 1);
    std::vsnprintf(buffer.data(), buffer.size(), fmt, argsCopy);
    va_end(argsCopy);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char prefix[64]{};
    std::snprintf(
        prefix,
        sizeof(prefix),
        "[%02u:%02u:%02u.%03u][%s][TID:%05lu] ",
        st.wHour,
        st.wMinute,
        st.wSecond,
        st.wMilliseconds,
        LevelToString(level),
        static_cast<unsigned long>(GetCurrentThreadId()));

    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_ && file_.is_open()) {
        file_ << prefix << buffer.data() << '\n';
        file_.flush();
    }

#ifdef _DEBUG
    OutputDebugStringA(prefix);
    OutputDebugStringA(buffer.data());
    OutputDebugStringA("\n");
#endif
}

} // namespace rdr2mod
