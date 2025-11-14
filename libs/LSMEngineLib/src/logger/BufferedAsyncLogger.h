#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Constants.h"
#include "IAsyncLogger.h"
#include "config/ConfigManager.h"
#include "config/ConfigurationConstants.h"

// LogLevel enum for log levels
enum class LogLevel { Info, Warn, Error, Debug };

// Helper to convert LogLevel to string
inline const char *LogLevelToString(const LogLevel level)
{
    switch (level)
    {
        case LogLevel::Info: return "INFO";
        case LogLevel::Warn: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Debug: return "DEBUG";
        default: return "UNKNOWN";
    }
}

class BufferedAsyncLogger final : public IAsyncLogger
{
public:
    explicit BufferedAsyncLogger()
    {
        dataDir_ = getConfig<std::string>(ConfigNames::DATA_DIR, std::string{DEFAULT_DATA_DIR});
        batchSize = getConfig<size_t>(ConfigNames::BUFFERED_LOG_BATCH_SIZE, BUFFERED_LOG_BATCH_SIZE);
        flushInterval = std::chrono::milliseconds(getConfig<size_t>(ConfigNames::BUFFERED_LOG_FLUSH_INTERVAL_MS, BUFFERED_LOG_FLUSH_INTERVAL_IN_MILLISECONDS));

        logDir = std::filesystem::path(dataDir_) / "logs";

        openNewLogFile();

        worker = std::thread(&BufferedAsyncLogger::run, this);
    }

    ~BufferedAsyncLogger() override
    {
        shutdown();
    }

    void log(const std::string &message) override
    {
        // push log message
        {
            std::lock_guard<std::mutex> lock(mtx);
            queue.push(message);
        }
        cv.notify_one();
    }

    void shutdown()
    {
        if (running.exchange(false))
        {
            cv.notify_all();
            if (worker.joinable()) worker.join();
            out.flush();
            out.close();
        }
    }

    // Singleton accessor
    static BufferedAsyncLogger &getInstance()
    {
        std::lock_guard<std::mutex> lock(instanceMutex);
        if (!instance)
        {
            instance = std::make_unique<BufferedAsyncLogger>();
        }
        return *instance;
    }

    static void destroyInstance()
    {
        std::lock_guard<std::mutex> lock(instanceMutex);
        if (instance)
        {
            instance->shutdown();
            instance.reset();
        }
    }

    template<typename... Args> static std::string formatLog(LogLevel level, const char *file, int line, const std::string &fmtstr, Args &&... args)
    {
        // Extract just the filename (remove a path)
        std::string filename = std::filesystem::path(file).filename().string();

        // Timestamp in ISO8601 format
        auto now = std::chrono::system_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
        std::time_t t = std::chrono::system_clock::to_time_t(now);
        std::tm tm = *std::localtime(&t);

        std::ostringstream ossTime;
        ossTime << std::put_time(&tm, "%Y-%m-%dT%H:%M:%S") << '.' << std::setw(3) << std::setfill('0') << ms.count();

        // Format the message with std::vformat
        std::string msg = std::vformat(fmtstr, std::make_format_args(args...));

        // JSON-style structured log
        std::ostringstream oss;
        oss << "{"
                << R"("timestamp":")" << ossTime.str() << "\","
                << R"("level":")" << LogLevelToString(level) << "\","
                << R"("file":")" << filename << "\","
                << "\"line\":" << line << ","
                << R"("message":")" << msg << "\""
                << "}";

        return oss.str();
    }

private: // generate log file name
    std::string generateLogFileName()
    {
        const auto now = std::chrono::system_clock::now();
        std::time_t t = std::chrono::system_clock::to_time_t(now);
        const std::tm tm = *std::localtime(&t);

        std::ostringstream oss;
        oss << logDir << "/lsmenginelog_";
        oss << std::put_time(&tm, "%Y%m%d_%H%M%S");
        oss << "_" << logFileSeq++ << ".log";

        return oss.str();
    }

    void openNewLogFile()
    {
        if (out.is_open()) out.close();

        std::filesystem::create_directories(logDir);
        currentLogFile = generateLogFileName();

        out.open(currentLogFile, std::ios::out | std::ios::app);
        if (!out.is_open())
        {
            throw std::runtime_error("Failed to open log file: " + currentLogFile);
        }
    }

    void rotateIfNeeded()
    {
        if (!currentLogFile.empty() && std::filesystem::exists(currentLogFile))
        {
            const auto sz = std::filesystem::file_size(currentLogFile);
            if (sz >= BUFFERED_LOG_MAX_FILE_SIZE)
            {
                openNewLogFile();
            }
        }
    }

private: // run flush thread
    void run()
    {
        std::vector<std::string> batch;
        batch.reserve(batchSize);
        auto nextFlush = std::chrono::steady_clock::now() + flushInterval;
        while (running || !queue.empty())
        {
            std::unique_lock<std::mutex> lock(mtx);
            cv.wait_until(lock, nextFlush, [&] { return !running || !queue.empty(); });
            while (!queue.empty() && batch.size() < batchSize)
            {
                batch.push_back(std::move(queue.front()));
                queue.pop();
            }
            lock.unlock();
            if (!batch.empty())
            {
                rotateIfNeeded();
                for (auto &msg: batch)
                {
                    out << msg << "\n";
                }
                out.flush();
                batch.clear();
            }
            nextFlush = std::chrono::steady_clock::now() + flushInterval;
        }
    }

private: // input
    std::string dataDir_;
    std::string logDir;
    size_t batchSize;
    std::chrono::milliseconds flushInterval;

private: // internal
    std::thread worker;
    std::mutex mtx;
    std::condition_variable cv;
    std::queue<std::string> queue;
    std::atomic<bool> running{true};
    std::ofstream out;

    std::string currentLogFile;
    size_t logFileSeq = 0;

private:
    static std::unique_ptr<BufferedAsyncLogger> instance;
    static std::mutex instanceMutex;
};

// Static member definitions (must be after class definition)
inline std::unique_ptr<BufferedAsyncLogger> BufferedAsyncLogger::instance = nullptr;
inline std::mutex BufferedAsyncLogger::instanceMutex;

// LOG macro for easy logging (robust for empty variadic args)
#define LOG(level, fmtstr, ...) \
    BufferedAsyncLogger::getInstance().log(BufferedAsyncLogger::formatLog(level, __FILE__, __LINE__, fmtstr, ##__VA_ARGS__))
