#pragma once
#include <Header.h>
#include "FileManager.h"

namespace fsser
{
    // ---------------------------
    // Forward declarations
    // ---------------------------
    class FileWriter;
    class FileReader;

    // ---------------------------
    // Binary serialization helpers (Serializer)
    // Responsibility: encode/decode primitives, varints, length-prefixed blobs/strings
    // ---------------------------
    class Serializer
    {
    public:
        // varint (unsigned LEB128) - these are independent of FileWriter/FileReader so keep implemented here
        static inline size_t encodeVarintToBuffer(uint64_t v, byte *out)
        {
            size_t i = 0;
            do
            {
                auto b = static_cast<uint8_t>(v & 0x7Fu);
                v >>= 7;
                if (v) b |= 0x80u;
                out[i++] = static_cast<byte>(b);
            } while (v);
            return i;
        }

        static inline size_t decodeVarintFromBuffer(const byte *src, const size_t len, uint64_t &out)
        {
            out = 0;
            int shift = 0;
            size_t i = 0;
            while (i < len && shift < 64)
            {
                const auto b = static_cast<uint8_t>(src[i++]);
                out |= static_cast<uint64_t>(b & 0x7Fu) << shift;
                if ((b & 0x80u) == 0)
                {
                    return i;
                }
                shift += 7;
            }

            return 0; // failure / overflow
        }

        // low-level fixed-size read/write (endianness handled)
        template<typename T> static inline void writeFixedTo(FileWriter &w, T val);

        template<typename T> static inline void readFixedFrom(const FileReader &r, off_t offset, T &out);

        // writers (implemented after FileWriter definition)
        static inline void putVarintToWriter(FileWriter &w, uint64_t v);

        static inline void putStringToWriter(FileWriter &w, const std::string &s);

        template<typename ByteVec> static inline void putBlobToWriter(FileWriter &w, const ByteVec &v);

        // convenience writers (implemented later)
        static inline void putU8ToWriter(FileWriter &w, uint8_t v);

        static inline void putU64ToWriter(FileWriter &w, uint64_t v);

        static inline void putOptionalStringToWriter(FileWriter &w, const std::optional<std::string> &s);

        static inline void writeString(FileWriter &w, const std::string &s);

        static inline void writeBlob(FileWriter &w, const Buffer &b);

        // -------- Streaming reader helpers (advance offset on success, return false on failure) --------
        // These helpers centralize bound checking and advance the provided offset.
        static inline bool getVarintFromReader(const FileReader &r, off_t &offset, const size_t fileSize, uint64_t &out);

        static inline bool getStringFromReader(const FileReader &r, off_t &offset, const size_t fileSize, std::string &out);

        static inline bool getBlobFromReader(const FileReader &r, off_t &offset, const size_t fileSize, Buffer &out);

        template<typename T> static inline bool getFixedFromReader(const FileReader &r, off_t &offset, const size_t fileSize, T &out);

        static inline bool getU8FromReader(const FileReader &r, off_t &offset, const size_t fileSize, uint8_t &out);

        static inline bool getU64FromReader(const FileReader &r, off_t &offset, const size_t fileSize, uint64_t &out);

        static inline bool getOptionalStringFromReader(const FileReader &r, off_t &offset, const size_t fileSize, std::optional<std::string> &out);

        // -------- Stream-based varint helpers (for std::ostringstream/std::istringstream) --------
        // These are convenience wrappers for working with standard streams
        static inline void writeVarintToStream(std::ostringstream &oss, uint64_t value);

        static inline uint64_t readVarintFromStream(std::istringstream &iss);
    };

    // ---------------------------
    // FileWriter / FileReader
    // Responsibility: buffered I/O over storage::FileManager
    // ---------------------------
    class FileWriter
    {
    public:
        explicit FileWriter(storage::FileManager &fm, const size_t bufSize = FILE_BUFFER_SIZE) : fm_(fm), buf_(bufSize)
        {
            if (!fm_.isOpen()) throw std::runtime_error("FileWriter requires FileManager open for write");
        }

        void appendRaw(const void *data, const size_t len)
        {
            auto p = static_cast<const std::byte *>(data);
            size_t remaining = len;
            while (remaining > 0)
            {
                size_t space = buf_.remaining();
                if (space == 0) flush();
                space = buf_.remaining();
                const size_t to_copy = std::min(remaining, space);
                buf_.append(p, to_copy);
                p += to_copy;
                remaining -= to_copy;
            }
        }

        void flush()
        {
            if (buf_.empty()) return;
            fm_.writeBuffer(buf_);
            buf_.clear();
            fm_.flush(); // ensure data is synced to the disk
        }

        [[nodiscard]] off_t position() const { return fm_.tell() + static_cast<off_t>(buf_.size()); }

        template<typename T> void appendPod(const T &v) { appendRaw(&v, sizeof(T)); }

        void close() { flush(); }

        [[nodiscard]] const Buffer &buffer() const { return buf_; }

    private:
        storage::FileManager &fm_;
        Buffer buf_;
    };

    class FileReader
    {
    public:
        explicit FileReader(storage::FileManager &fm) : fm_(fm)
        {
            if (!fm_.isOpen()) throw std::runtime_error("FileReader requires FileManager open for read");
        }

        void readAt(void *outBuf, const size_t len, const off_t offset) const
        {
            fm_.preadInto(outBuf, len, offset);
        }

        void readAtBuffer(Buffer &buf, const size_t len, const off_t offset) const
        {
            fm_.preadBuffer(buf, len, offset);
        }

    private:
        storage::FileManager &fm_;
    };

    // Template method implementations
    template<typename T> inline void Serializer::writeFixedTo(FileWriter &w, T val)
    {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        if constexpr (sizeof(T) > 1)
        {
            if constexpr (std::endian::native == std::endian::little) { val = std::byteswap(val); }
        }
        w.appendRaw(&val, sizeof(T));
    }

    template<typename T> inline void Serializer::readFixedFrom(const FileReader &r, const off_t offset, T &out)
    {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        r.readAt(&out, sizeof(T), offset);
        if constexpr (sizeof(T) > 1)
        {
            if constexpr (std::endian::native == std::endian::little) { out = std::byteswap(out); }
        }
    }

    // Implementations of Serializer helpers that depend on FileWriter/FileReader
    inline void Serializer::putVarintToWriter(FileWriter &w, const uint64_t v)
    {
        byte temp[10];
        const size_t length = encodeVarintToBuffer(v, temp);
        w.appendRaw(temp, length);
    }

    inline void Serializer::putStringToWriter(FileWriter &w, const std::string &s)
    {
        putVarintToWriter(w, s.size());
        if (!s.empty()) w.appendRaw(s.data(), s.size());
    }

    template<typename ByteVec> inline void Serializer::putBlobToWriter(FileWriter &w, const ByteVec &v)
    {
        putVarintToWriter(w, v.size());
        if (!v.empty()) w.appendRaw(reinterpret_cast<const std::byte *>(v.data()), v.size());
    }

    inline void Serializer::putU8ToWriter(FileWriter &w, const uint8_t v) { w.appendRaw(&v, 1); }
    inline void Serializer::putU64ToWriter(FileWriter &w, const uint64_t v) { writeFixedTo(w, v); }

    inline void Serializer::putOptionalStringToWriter(FileWriter &w, const std::optional<std::string> &s)
    {
        if (s.has_value())
        {
            putU8ToWriter(w, 1);
            putStringToWriter(w, *s);
        }
        else { putU8ToWriter(w, 0); }
    }

    // Simple helpers for writing small primitives (kept for compatibility)
    inline void Serializer::writeString(FileWriter &w, const std::string &s)
    {
        Serializer::putVarintToWriter(w, s.size());
        if (!s.empty()) w.appendRaw(s.data(), s.size());
    }

    inline void Serializer::writeBlob(FileWriter &w, const Buffer &b)
    {
        Serializer::putVarintToWriter(w, b.size());
        if (!b.empty()) w.appendRaw(b.data(), b.size());
    }

    inline bool Serializer::getVarintFromReader(const FileReader &r, off_t &offset, const size_t fileSize, uint64_t &out)
    {
        constexpr size_t MAX_VARINT = 10;
        if (static_cast<size_t>(offset) >= fileSize) return false;
        const size_t remaining = fileSize - static_cast<size_t>(offset);
        const size_t toRead = std::min(remaining, MAX_VARINT);
        if (toRead == 0) return false;

        std::vector<byte> tmp(toRead);
        try { r.readAt(tmp.data(), toRead, offset); }
        catch (...) { return false; }

        const size_t consumed = decodeVarintFromBuffer(tmp.data(), toRead, out);
        if (consumed == 0) return false;
        offset += static_cast<off_t>(consumed);
        return true;
    }

    inline bool Serializer::getStringFromReader(const FileReader &r, off_t &offset, const size_t fileSize, std::string &out)
    {
        uint64_t len = 0;
        if (!getVarintFromReader(r, offset, fileSize, len)) return false;
        if (static_cast<size_t>(offset) + len > fileSize) return false;
        if (len == 0)
        {
            out.clear();
            return true;
        }
        out.resize(len);
        try { r.readAt(&out[0], static_cast<size_t>(len), offset); }
        catch (...) { return false; }
        offset += static_cast<off_t>(len);
        return true;
    }

    inline bool Serializer::getBlobFromReader(const FileReader &r, off_t &offset, const size_t fileSize, Buffer &out)
    {
        uint64_t len = 0;
        if (!getVarintFromReader(r, offset, fileSize, len)) return false;
        if (static_cast<size_t>(offset) + len > fileSize) return false;
        if (len == 0)
        {
            out.clear();
            return true;
        }
        std::vector<std::byte> tmp(len);
        try { r.readAt(tmp.data(), len, offset); }
        catch (...) { return false; }
        out.append(tmp.data(), len);
        offset += static_cast<off_t>(len);
        return true;
    }

    template<typename T> inline bool Serializer::getFixedFromReader(const FileReader &r, off_t &offset, const size_t fileSize, T &out)
    {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        if (static_cast<size_t>(offset) + sizeof(T) > fileSize) return false;
        try { readFixedFrom(r, offset, out); }
        catch (...) { return false; }
        offset += static_cast<off_t>(sizeof(T));
        return true;
    }

    inline bool Serializer::getU8FromReader(const FileReader &r, off_t &offset, const size_t fileSize, uint8_t &out)
    {
        return getFixedFromReader(r, offset, fileSize, out);
    }

    inline bool Serializer::getU64FromReader(const FileReader &r, off_t &offset, const size_t fileSize, uint64_t &out)
    {
        return getFixedFromReader(r, offset, fileSize, out);
    }

    inline bool Serializer::getOptionalStringFromReader(const FileReader &r, off_t &offset, const size_t fileSize, std::optional<std::string> &out)
    {
        uint8_t hasVal = 0;
        if (!getU8FromReader(r, offset, fileSize, hasVal)) return false;
        if (hasVal)
        {
            std::string s;
            if (!getStringFromReader(r, offset, fileSize, s)) return false;
            out = std::move(s);
        }
        else { out = std::nullopt; }
        return true;
    }

    // ========================================================================
    // Stream-based varint helpers implementation
    // ========================================================================
    inline void Serializer::writeVarintToStream(std::ostringstream &oss, uint64_t value)
    {
        byte buf[10];
        size_t len = encodeVarintToBuffer(value, buf);
        oss.write(reinterpret_cast<const char *>(buf), static_cast<std::streamsize>(len));
    }

    inline uint64_t Serializer::readVarintFromStream(std::istringstream &iss)
    {
        uint64_t value = 0;
        size_t shift = 0;
        while (true)
        {
            char byte;
            if (!iss.read(&byte, 1)) throw std::runtime_error("Failed to read varint from stream");
            value |= static_cast<uint64_t>(static_cast<uint8_t>(byte) & 0x7F) << shift;
            if ((static_cast<uint8_t>(byte) & 0x80) == 0) break;
            shift += 7;
            if (shift >= 64) throw std::runtime_error("Varint overflow in stream");
        }
        return value;
    }
}
