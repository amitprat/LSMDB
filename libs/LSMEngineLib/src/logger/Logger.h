#pragma once
#include <format>
#include <string>
#include <utility>
#include "BufferedAsyncLogger.h"

class Logger
{
    std::string name;

public:
    explicit Logger(std::string name_) : name(std::move(name_))
    {
    }

    template<typename... Args> void info(const std::string &fmtstr, Args &&... args) const
    {
        log(LogLevel::Info, fmtstr, std::forward<Args>(args)...);
    }

    template<typename... Args> void warn(const std::string &fmtstr, Args &&... args) const
    {
        log(LogLevel::Warn, fmtstr, std::forward<Args>(args)...);
    }

    template<typename... Args> void error(const std::string &fmtstr, Args &&... args) const
    {
        log(LogLevel::Error, fmtstr, std::forward<Args>(args)...);
    }

    template<typename... Args> void debug(const std::string &fmtstr, Args &&... args) const
    {
        log(LogLevel::Debug, fmtstr, std::forward<Args>(args)...);
    }

    template<typename... Args> static void log(const std::string &loggerName, LogLevel level, const std::string &fmtstr, Args &&... args)
    {
        Logger logger(loggerName);
        switch (level)
        {
            case LogLevel::Info: logger.info(fmtstr, std::forward<Args>(args)...);
                break;
            case LogLevel::Warn: logger.warn(fmtstr, std::forward<Args>(args)...);
                break;
            case LogLevel::Error: logger.error(fmtstr, std::forward<Args>(args)...);
                break;
            case LogLevel::Debug: logger.debug(fmtstr, std::forward<Args>(args)...);
                break;
        }
    }

private:
    template<typename... Args> void log(LogLevel level, const std::string &fmtstr, Args &&... args) const
    {
        const std::string msg = format("[{}] [{}] {}", logLevelToString(level), name,
                                       format(fmtstr, std::forward<Args>(args)...));
        BufferedAsyncLogger::getInstance().log(msg);
    }

    static std::string logLevelToString(const LogLevel level)
    {
        switch (level)
        {
            case LogLevel::Info: return "INFO";
            case LogLevel::Warn: return "WARN";
            case LogLevel::Error: return "ERROR";
            case LogLevel::Debug: return "DEBUG";
        }
        return "UNKNOWN";
    }
};

class LoggerFactory
{
public:
    static Logger getLogger(const std::string &name)
    {
        return Logger(name);
    }
};
