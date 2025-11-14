#pragma once

#include <memory>
#include <string>
#include "database/DatabaseEngine.h"

namespace lsm
{
    // Lightweight HTTP server facade that exposes LSM DB operations over JSON/HTTP.
    // Implementation will use a small HTTP framework (e.g., cpp-httplib) internally.
    class LSMHttpServer
    {
    public:
        // Construct an HTTP server bound to the given address/port.
        // If port == 0, an ephemeral port may be chosen by the implementation.
        explicit LSMHttpServer(int port, std::string bindAddress = "0.0.0.0");

        // Optionally construct from an existing DatabaseEngine instance.
        LSMHttpServer(std::shared_ptr<DatabaseEngine> engine,
                      int port,
                      std::string bindAddress = "0.0.0.0");

        ~LSMHttpServer();

        // Non-copyable
        LSMHttpServer(const LSMHttpServer &) = delete;

        LSMHttpServer &operator=(const LSMHttpServer &) = delete;

        // Movable
        LSMHttpServer(LSMHttpServer &&) noexcept;

        LSMHttpServer &operator=(LSMHttpServer &&) noexcept;

        // Configure the number of worker threads (must be called before start()).
        void setNumThreads(std::size_t numThreads) const;

        // Optional base path for all routes, e.g. "/v1/lsmdb".
        void setBasePath(std::string basePath) const;

        // Start the server in blocking mode (runs the event loop until stop() is called
        // from another thread or the process is terminated).
        void start() const;

        // Start the server in a background thread.
        void startAsync() const;

        // Request the server to stop and join any background worker thread.
        void stop() const;

        // Return the TCP port the server is bound to.
        [[nodiscard]] int port() const;

    private:
        class Impl;
        std::unique_ptr<Impl> impl_;
    };
} // namespace lsm
