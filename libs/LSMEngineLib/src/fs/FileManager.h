#pragma once
#include <Header.h>
#include "Buffer.h"
#include "Constants.h"

namespace storage
{
    enum class FileOpenMode { CACHED, DIRECT_IO, ASYNC_BUFFERED };

    enum class FlushMode { NONE, DATA_ONLY, FULL_SYNC };

    enum class FileType { WRITE_AHEAD_LOG, BLOCK_METADATA, SORTED_RUN, INDEX_FILE, TEMP_FILE };

    class IFileManager
    {
    public:
        virtual ~IFileManager() = default;

        virtual void openForReadWrite(bool append = false, bool create = true) = 0;

        virtual void openForWrite(bool append = false, bool create = true) = 0;

        virtual void openForRead() = 0;

        [[nodiscard]] virtual bool isOpen() const = 0;

        virtual void writeBuffer(const Buffer &buf) = 0;

        virtual void writeBuffer(const Buffer &buf, size_t offset, size_t length) = 0;

        virtual void writeFully(const void *data, size_t size) = 0;

        virtual void readBuffer(Buffer &buf, size_t len) = 0;

        virtual void preadBuffer(Buffer &buf, size_t len, off_t offset) const = 0;

        // fast pread into user-provided buffer (no Buffer allocation)
        virtual void preadInto(void *out, size_t len, off_t offset) const = 0;

        virtual void readAppendBuffer(Buffer &buf, size_t len) = 0;

        virtual off_t seek(off_t offset, int whence = SEEK_SET) = 0;

        [[nodiscard]] virtual off_t tell() const = 0;

        [[nodiscard]] virtual size_t size() const = 0;

        virtual void preallocate(size_t sz) = 0;

        virtual void flush(FlushMode mode = FlushMode::DATA_ONLY) = 0;
    };

    /*
     FileManager: POSIX-focused file handle wrapper.
     - Owns a file descriptor.
     - Provides read/pread/write/preallocate/flush/seek/size/etc.
     - All direct system calls are inside this class.
    */
    class FileManager final : public IFileManager
    {
    public:
        explicit FileManager(std::string path = {},
                             const FileOpenMode mode = FileOpenMode::CACHED,
                             const FileType type = FileType::SORTED_RUN,
                             const size_t buffer_size = FILE_BUFFER_SIZE) : path_(std::move(path)),
                                                                            mode_(mode),
                                                                            type_(type),
                                                                            buffer_size_(buffer_size),
                                                                            fd_(-1)
        {
        }

        ~FileManager() override
        {
            try { close(); }
            catch (...)
            {
            }
        }

        FileManager(const FileManager &) = delete;

        FileManager &operator=(const FileManager &) = delete;

        FileManager(FileManager &&o) noexcept : path_(std::move(o.path_)),
                                                mode_(o.mode_),
                                                type_(o.type_),
                                                buffer_size_(o.buffer_size_),
                                                fd_(o.fd_)
        {
            o.fd_ = -1;
        }

        FileManager &operator=(FileManager &&o) noexcept
        {
            if (this != &o)
            {
                close();
                path_ = std::move(o.path_);
                mode_ = o.mode_;
                type_ = o.type_;
                buffer_size_ = o.buffer_size_;
                fd_ = o.fd_;
                o.fd_ = -1;
            }
            return *this;
        }

        // Helper to retry syscalls interrupted by signals
        template<typename Fn> static auto retry_on_eintr(Fn &&fn)
        {
            using Ret = decltype(fn());
            while (true)
            {
                Ret r = fn();
                if constexpr (std::is_integral_v<Ret>)
                {
                    if (r == -1 && errno == EINTR) continue;
                }
                return r;
            }
        }

        void openForReadWrite(const bool append = true, const bool create = false) override
        {
            int flags = O_RDWR;
            if (create) flags |= O_CREAT;
            if (append) flags |= O_APPEND;

            if (mode_ == FileOpenMode::DIRECT_IO)
            {
#ifdef O_DIRECT
                flags |= O_DIRECT;
#endif
            }
            if (mode_ == FileOpenMode::ASYNC_BUFFERED)
            {
#ifdef O_ASYNC
                flags |= O_ASYNC;
#endif
            }

            fd_ = retry_on_eintr([&]() { return ::open(path_.c_str(), flags, 0644); });
            if (fd_ < 0) throw std::system_error(errno, std::system_category(), "openForReadWrite failed: " + path_);
        }

        // open for write (create/truncate/append)
        void openForWrite(const bool append = true, const bool create = true) override
        {
            int flags = O_WRONLY;
            if (create) flags |= O_CREAT;
            if (append) flags |= O_APPEND;
            else flags |= O_TRUNC;

            if (mode_ == FileOpenMode::DIRECT_IO)
            {
#ifdef O_DIRECT
                flags |= O_DIRECT;
#endif
            }
            if (mode_ == FileOpenMode::ASYNC_BUFFERED)
            {
#ifdef O_ASYNC
                flags |= O_ASYNC;
#endif
            }

            fd_ = retry_on_eintr([&]() { return ::open(path_.c_str(), flags, 0644); });
            if (fd_ < 0) throw std::system_error(errno, std::system_category(), "openForWrite failed: " + path_);
        }

        // open for read-only
        void openForRead() override
        {
            int flags = O_RDONLY;
            if (mode_ == FileOpenMode::DIRECT_IO)
            {
#ifdef O_DIRECT
                flags |= O_DIRECT;
#endif
            }
            fd_ = retry_on_eintr([&]() { return ::open(path_.c_str(), flags); });
            if (fd_ < 0) throw std::system_error(errno, std::system_category(), "openForRead failed: " + path_);
        }

        [[nodiscard]] bool isOpen() const override { return fd_ >= 0; }

        void writeBuffer(const Buffer &buf) override
        {
            writeFully(buf.data(), buf.size());
        }

        void writeBuffer(const Buffer &buf, const size_t offset, const size_t length) override
        {
            if (offset + length > buf.size())
            {
                throw std::out_of_range("writeBuffer: offset + length exceeds buffer size");
            }
            writeFully(static_cast<const byte *>(buf.data()) + offset, length);
        }

        void writeFully(const void *buf, const size_t len) override
        {
            LSM_COUNTER_ADD(MetricId::FsWriteBytes, MetricsComponentId::FileManager);
            LSM_COUNTER_ADD(MetricId::FsWriteCount, MetricsComponentId::FileManager);

            if (fd_ < 0) throw std::runtime_error("writeFully: file not open");

            const uint8_t *p = static_cast<const uint8_t *>(buf);
            size_t remaining = len;
            while (remaining > 0)
            {
                const ssize_t n = retry_on_eintr([&]() { return ::write(fd_, p, remaining); });
                if (n < 0) throw std::system_error(errno, std::system_category(), "writeFully failed");
                if (n == 0) throw std::runtime_error("writeFully: unexpected zero bytes written");

                p += n;
                remaining -= static_cast<size_t>(n);
            }
        }

        void readBuffer(Buffer &buf, const size_t len) override
        {
            LSM_COUNTER_ADD(MetricId::FsReadBytes, MetricsComponentId::FileManager);
            LSM_COUNTER_ADD(MetricId::FsReadCount, MetricsComponentId::FileManager);

            if (fd_ < 0) throw std::runtime_error("readBuffer: file not open");
            if (buf.capacity() < len)
            {
                buf.resize(len);
            }
            buf.clear();

            size_t remaining = len;
            while (remaining > 0)
            {
                const ssize_t n = retry_on_eintr([&]() { return ::read(fd_, buf.byteData() + buf.size(), remaining); });
                if (n < 0) throw std::system_error(errno, std::system_category(), "readBuffer failed");
                if (n == 0) throw std::runtime_error("readBuffer: unexpected EOF");

                buf.setSize(buf.size() + n);
                remaining -= static_cast<size_t>(n);
            }
        }

        void preadBuffer(Buffer &buf, const size_t len, const off_t offset) const override
        {
            if (fd_ < 0) throw std::runtime_error("preadBuffer: file not open");
            if (buf.capacity() < len)
            {
                buf.resize(len);
            }
            buf.clear();

            size_t remaining = len;
            off_t current_offset = offset;
            while (remaining > 0)
            {
                const ssize_t n = retry_on_eintr([&]() { return ::pread(fd_, buf.byteData() + buf.size(), remaining, current_offset); });
                if (n < 0) throw std::system_error(errno, std::system_category(), "preadBuffer failed");
                if (n == 0) throw std::runtime_error("preadBuffer: unexpected EOF");

                buf.setSize(buf.size() + n);
                current_offset += n;
                remaining -= static_cast<size_t>(n);
            }
        }

        // Fast pread directly into the caller buffer (no Buffer intermediate)
        void preadInto(void *out, const size_t len, const off_t offset) const override
        {
            if (fd_ < 0) throw std::runtime_error("preadInto: file not open");
            if (len == 0) return;

            size_t remaining = len;
            off_t current_offset = offset;
            uint8_t *p = static_cast<uint8_t *>(out);
            while (remaining > 0)
            {
                const ssize_t n = retry_on_eintr([&]() { return ::pread(fd_, p, remaining, current_offset); });
                if (n < 0) throw std::system_error(errno, std::system_category(), "preadInto failed");
                if (n == 0) throw std::runtime_error("preadInto: unexpected EOF");
                p += n;
                current_offset += n;
                remaining -= static_cast<size_t>(n);
            }
        }

        void readAppendBuffer(Buffer &buf, const size_t len) override
        {
            if (fd_ < 0) throw std::runtime_error("readAppendBuffer: file not open");

            buf.ensureCapacity(buf.size() + len);
            size_t remaining = len;

            while (remaining > 0)
            {
                const ssize_t n = retry_on_eintr([&]() { return ::read(fd_, buf.byteData() + buf.size(), remaining); });
                if (n < 0) throw std::system_error(errno, std::system_category(), "readAppendBuffer failed");
                if (n == 0) throw std::runtime_error("readAppendBuffer: unexpected EOF");

                buf.setSize(buf.size() + n);
                remaining -= static_cast<size_t>(n);
            }
        }

        // seek
        off_t seek(const off_t offset, const int whence = SEEK_SET) override
        {
            if (fd_ < 0) throw std::runtime_error("seek: file not open");

            const off_t r = retry_on_eintr([&]() { return lseek(fd_, offset, whence); });
            if (r < 0) throw std::system_error(errno, std::system_category(), "seek failed");

            return r;
        }

        // get current position
        [[nodiscard]] off_t tell() const override
        {
            if (fd_ < 0) throw std::runtime_error("tell: file not open");

            const off_t pos = retry_on_eintr([&]() { return lseek(fd_, 0, SEEK_CUR); });
            if (pos < 0) throw std::system_error(errno, std::system_category(), "tell failed");

            return pos;
        }

        // get file size
        [[nodiscard]] size_t size() const override
        {
            if (fd_ < 0) throw std::runtime_error("size: file not open");

            struct stat st{};
            if (fstat(fd_, &st) < 0) throw std::system_error(errno, std::system_category(), "fstat failed");
            return static_cast<size_t>(st.st_size);
        }

        // preallocate
        void preallocate(const size_t sz) override
        {
#ifdef __linux__
            if (fallocate(fd_, 0, 0, static_cast<off_t>(sz)) < 0)
            {
                // fallback
                if (ftruncate(fd_, static_cast<off_t>(sz)) < 0) throw std::system_error(errno, std::system_category(), "preallocate failed");
            }
#else
            if (ftruncate(fd_, static_cast<off_t>(sz)) < 0) throw std::system_error(errno, std::system_category(), "preallocate failed");
#endif
        }

        // flush/durability
        void flush(const FlushMode mode = FlushMode::DATA_ONLY) override
        {
            LSM_COUNTER_ADD(MetricId::FsFlushCount, MetricsComponentId::FileManager);
            LSM_SCOPED_TIMER(MetricId::FsFlushDuration, MetricsComponentId::FileManager);

            if (fd_ < 0) throw std::runtime_error("flush: file not open");
            if (mode == FlushMode::NONE) return;

            if (mode == FlushMode::DATA_ONLY)
            {
#ifdef __APPLE__
                if (fcntl(fd_, F_FULLFSYNC) < 0)
                {
                    // fallback to fsync if full sync is not available for this fd
                    if (fsync(fd_) < 0) throw std::system_error(errno, std::system_category(), "flush DATA_ONLY failed");
                }
#else
                if (fdatasync(fd_) < 0) throw std::system_error(errno, std::system_category(), "flush DATA_ONLY failed");
#endif
            }
            else
            {
                if (fsync(fd_) < 0) throw std::system_error(errno, std::system_category(), "flush FULL_SYNC failed");
            }
        }

        // POSIX advice helpers (no-ops if not available)
        void adviseSequential() const
        {
#ifdef POSIX_FADV_SEQUENTIAL
            posix_fadvise(fd_, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
        }

        void adviseRandom() const
        {
#ifdef POSIX_FADV_RANDOM
            posix_fadvise(fd_, 0, 0, POSIX_FADV_RANDOM);
#endif
        }

        void adviseWillNeed(off_t off, size_t len) const
        {
#ifdef POSIX_FADV_WILLNEED
            posix_fadvise(fd_, off, len, POSIX_FADV_WILLNEED);
#endif
        }

        void adviseDontNeed(off_t off, size_t len) const
        {
#ifdef POSIX_FADV_DONTNEED
            posix_fadvise(fd_, off, len, POSIX_FADV_DONTNEED);
#endif
        }

        // close
        void close()
        {
            if (fd_ >= 0)
            {
                ::close(fd_);
                fd_ = -1;
            }
        }

        // expose fd for advanced uses (careful)
        [[nodiscard]] int fd() const noexcept { return fd_; }
        [[nodiscard]] const std::string &path() const noexcept { return path_; }

    private:
        std::string path_;
        FileOpenMode mode_;
        FileType type_;
        size_t buffer_size_;

        int fd_;
    };
} // namespace storage
