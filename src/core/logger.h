#pragma once

#include <cstdarg>
#include <fstream>
#include <mutex>
#include <string>

namespace rdr2mod {

enum class LogLevel {
    Debug = 0,
    Info  = 1,
    Warn  = 2,
    Error = 3,
};

class Logger {
public:
    static Logger& Instance();

    void Init(const std::wstring& logPath, LogLevel minLevel = LogLevel::Info);
    void Shutdown();
    void SetMinLevel(LogLevel minLevel);

    void Log(LogLevel level, const char* fmt, ...);

private:
    Logger() = default;
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    std::mutex mutex_;
    std::ofstream file_;
    LogLevel minLevel_ = LogLevel::Info;
    bool initialized_ = false;
};

} // namespace rdr2mod

#define LOG_DEBUG(fmt, ...) ::rdr2mod::Logger::Instance().Log(::rdr2mod::LogLevel::Debug, fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...)  ::rdr2mod::Logger::Instance().Log(::rdr2mod::LogLevel::Info,  fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)  ::rdr2mod::Logger::Instance().Log(::rdr2mod::LogLevel::Warn,  fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) ::rdr2mod::Logger::Instance().Log(::rdr2mod::LogLevel::Error, fmt, ##__VA_ARGS__)
