#include "TestBase.h"
#include "fs/FileManager.h"

using namespace storage;
namespace fs = std::filesystem;

class FileManagerTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        fs::remove_all(dataDir);
        fs::create_directories(dataDir);
    }

    void TearDown() override
    {
        fs::remove_all(dataDir);
    }

    [[nodiscard]] static std::string getTestPath(const std::string &filename)
    {
        return std::string(dataDir) + "/" + filename;
    }

    // Helper to verify file contents
    static std::string readFileContents(const std::string &path)
    {
        std::ifstream ifs(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>()};
    }

    constexpr static auto dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/tests/LSMEngineLibTests/trash/";
};

// ========== Basic Operations Tests ==========

TEST_F(FileManagerTests, ConstructorAndDestructor)
{
    FileManager fm(getTestPath("test.dat"));
    EXPECT_FALSE(fm.isOpen());
    EXPECT_EQ(fm.path(), getTestPath("test.dat"));
}

TEST_F(FileManagerTests, OpenForWriteCreatesFile)
{
    std::string path = getTestPath("new_file.dat");
    EXPECT_FALSE(fs::exists(path));

    FileManager fm(path);
    fm.openForWrite();
    EXPECT_TRUE(fm.isOpen());
    fm.close();

    EXPECT_TRUE(fs::exists(path));
}

TEST_F(FileManagerTests, OpenForReadFailsOnNonexistentFile)
{
    FileManager fm(getTestPath("nonexistent.dat"));
    EXPECT_THROW(fm.openForRead(), std::system_error);
}

TEST_F(FileManagerTests, CloseIdempotent)
{
    FileManager fm(getTestPath("test.dat"));
    fm.openForWrite();
    fm.close();
    EXPECT_NO_THROW(fm.close()); // Second close should not throw
    EXPECT_FALSE(fm.isOpen());
}

// ========== Write Operations Tests ==========

TEST_F(FileManagerTests, WriteFullyBasic)
{
    std::string path = getTestPath("write_test.dat");
    FileManager fm(path);
    fm.openForWrite();

    const char *data = "Hello, World!";
    size_t len = std::strlen(data);

    EXPECT_NO_THROW(fm.writeFully(data, len));
    fm.close();

    std::string contents = readFileContents(path);
    EXPECT_EQ(contents, data);
}

TEST_F(FileManagerTests, WriteFullyLargeData)
{
    std::string path = getTestPath("large_write.dat");
    FileManager fm(path);
    fm.openForWrite();

    std::string large_data(1024 * 1024, 'X'); // 1MB of 'X'
    fm.writeFully(large_data.data(), large_data.size());
    fm.close();

    std::string contents = readFileContents(path);
    EXPECT_EQ(contents.size(), large_data.size());
    EXPECT_EQ(contents, large_data);
}

TEST_F(FileManagerTests, WriteTruncatesExistingFile)
{
    std::string path = getTestPath("truncate_test.dat");

    // Write initial data
    {
        FileManager fm(path);
        fm.openForWrite();
        std::string data1 = "Initial long content";
        fm.writeFully(data1.data(), data1.size());
        fm.close();
    }

    // Overwrite with shorter data
    {
        FileManager fm(path);
        fm.openForWrite(false, true); // truncate
        std::string data2 = "Short";
        fm.writeFully(data2.data(), data2.size());
        fm.close();
    }

    std::string contents = readFileContents(path);
    EXPECT_EQ(contents, "Short");
}

TEST_F(FileManagerTests, WriteAppendMode)
{
    std::string path = getTestPath("append_test.dat");

    // Write initial data
    {
        FileManager fm(path);
        fm.openForWrite();
        std::string data1 = "First ";
        fm.writeFully(data1.data(), data1.size());
        fm.close();
    }

    // Append more data
    {
        FileManager fm(path);
        fm.openForWrite(true, true); // append mode
        std::string data2 = "Second";
        fm.writeFully(data2.data(), data2.size());
        fm.close();
    }

    std::string contents = readFileContents(path);
    EXPECT_EQ(contents, "First Second");
}

TEST_F(FileManagerTests, WriteBufferBasic)
{
    std::string path = getTestPath("write_buffer_test.dat");
    FileManager fm(path);
    fm.openForWrite();

    Buffer buf(100);
    std::string data = "Buffer test data";
    buf.append(data.data(), data.size());

    fm.writeBuffer(buf);
    fm.close();

    const std::string contents = readFileContents(path);
    EXPECT_EQ(contents, data);
}

TEST_F(FileManagerTests, WriteBufferWithOffsetAndLength)
{
    std::string path = getTestPath("write_buffer_partial.dat");
    FileManager fm(path);
    fm.openForWrite();

    Buffer buf(100);
    std::string data = "0123456789ABCDEF";
    buf.append(data.data(), data.size());

    // Write-only "456,789" (offset 4, length 6)
    fm.writeBuffer(buf, 4, 6);
    fm.close();

    const std::string contents = readFileContents(path);
    EXPECT_EQ(contents, "456789");
}

TEST_F(FileManagerTests, WriteBufferInvalidRange)
{
    std::string path = getTestPath("write_buffer_invalid.dat");
    FileManager fm(path);
    fm.openForWrite();

    Buffer buf(10);
    buf.append("test", 4);

    EXPECT_THROW(fm.writeBuffer(buf, 2, 10), std::out_of_range);
    fm.close();
}

// ========== Read Operations Tests ==========

TEST_F(FileManagerTests, ReadBufferBasic)
{
    std::string path = getTestPath("read_test.dat");
    std::string expected = "Read test data";

    // Write test data
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs << expected;
    }

    // Read using FileManager
    FileManager fm(path);
    fm.openForRead();

    Buffer buf(100);
    fm.readBuffer(buf, expected.size());

    std::string result(static_cast<const char *>(buf.data()), buf.size());
    EXPECT_EQ(result, expected);
    fm.close();
}

TEST_F(FileManagerTests, ReadBufferAutoResize)
{
    std::string path = getTestPath("read_resize.dat");
    std::string expected(1000, 'Y'); {
        std::ofstream ofs(path, std::ios::binary);
        ofs << expected;
    }

    FileManager fm(path);
    fm.openForRead();

    Buffer buf(10); // Small initial capacity
    EXPECT_EQ(buf.capacity(), 10);

    fm.readBuffer(buf, expected.size()); // Should auto-resize

    EXPECT_GE(buf.capacity(), expected.size());
    EXPECT_EQ(buf.size(), expected.size());

    std::string result(static_cast<const char *>(buf.data()), buf.size());
    EXPECT_EQ(result, expected);
    fm.close();
}

TEST_F(FileManagerTests, ReadBufferEOF)
{
    std::string path = getTestPath("read_eof.dat"); {
        std::ofstream ofs(path, std::ios::binary);
        ofs << "Short";
    }

    FileManager fm(path);
    fm.openForRead();

    Buffer buf(100);
    EXPECT_THROW(fm.readBuffer(buf, 100), std::runtime_error); // Try to read more than available
    fm.close();
}

TEST_F(FileManagerTests, PreadBufferBasic)
{
    std::string path = getTestPath("pread_test.dat"); {
        std::string data = "0123456789ABCDEF";
        std::ofstream ofs(path, std::ios::binary);
        ofs << data;
    }

    FileManager fm(path);
    fm.openForRead();

    Buffer buf(100);
    fm.preadBuffer(buf, 6, 4); // Read 6 bytes starting at offset 4

    std::string result(static_cast<const char *>(buf.data()), buf.size());
    EXPECT_EQ(result, "456789");

    // Verify file position unchanged
    EXPECT_EQ(fm.tell(), 0);
    fm.close();
}

TEST_F(FileManagerTests, PreadBufferMultipleReads)
{
    std::string path = getTestPath("pread_multiple.dat"); {
        std::string data = "ABCDEFGHIJKLMNOP";
        std::ofstream ofs(path, std::ios::binary);
        ofs << data;
    }

    FileManager fm(path);
    fm.openForRead();

    Buffer buf1(100);
    fm.preadBuffer(buf1, 4, 0); // "ABCD"

    Buffer buf2(100);
    fm.preadBuffer(buf2, 4, 8); // "IJKL"

    std::string result1(static_cast<const char *>(buf1.data()), buf1.size());
    std::string result2(static_cast<const char *>(buf2.data()), buf2.size());

    EXPECT_EQ(result1, "ABCD");
    EXPECT_EQ(result2, "IJKL");
    EXPECT_EQ(fm.tell(), 0); // Position still at the start
    fm.close();
}

TEST_F(FileManagerTests, ReadAppendBuffer)
{
    std::string path = getTestPath("read_append.dat");
    std::string data = "Append test data"; {
        std::ofstream ofs(path, std::ios::binary);
        ofs << data;
    }

    FileManager fm(path);
    fm.openForRead();

    Buffer buf(100);
    buf.append("Prefix: ", 8);

    size_t initial_size = buf.size();
    fm.readAppendBuffer(buf, data.size());

    EXPECT_EQ(buf.size(), initial_size + data.size());

    std::string result(static_cast<const char *>(buf.data()), buf.size());
    EXPECT_EQ(result, "Prefix: " + data);
    fm.close();
}

// ========== Seek and Tell Tests ==========

TEST_F(FileManagerTests, SeekAndTell)
{
    std::string path = getTestPath("seek_test.dat"); {
        std::string data = "0123456789";
        std::ofstream ofs(path, std::ios::binary);
        ofs << data;
    }

    FileManager fm(path);
    fm.openForRead();

    EXPECT_EQ(fm.tell(), 0);

    fm.seek(5);
    EXPECT_EQ(fm.tell(), 5);

    fm.seek(3, SEEK_CUR);
    EXPECT_EQ(fm.tell(), 8);

    fm.seek(-2, SEEK_END);
    EXPECT_EQ(fm.tell(), 8);

    fm.close();
}

TEST_F(FileManagerTests, SeekInvalidPosition)
{
    std::string path = getTestPath("seek_invalid.dat"); {
        std::ofstream ofs(path, std::ios::binary);
        ofs << "test";
    }

    FileManager fm(path);
    fm.openForRead();

    // Seeking to negative position should fail
    EXPECT_THROW(fm.seek(-10), std::system_error);
    fm.close();
}

// ========== Size and Metadata Tests ==========

TEST_F(FileManagerTests, FileSizeEmpty)
{
    std::string path = getTestPath("empty.dat"); {
        std::ofstream ofs(path, std::ios::binary);
    }

    FileManager fm(path);
    fm.openForRead();

    EXPECT_EQ(fm.size(), 0);
    fm.close();
}

TEST_F(FileManagerTests, FileSizeNonEmpty)
{
    std::string path = getTestPath("sized.dat"); {
        std::string data(12345, 'Z');
        std::ofstream ofs(path, std::ios::binary);
        ofs << data;
    }

    FileManager fm(path);
    fm.openForRead();

    EXPECT_EQ(fm.size(), 12345);
    fm.close();
}

TEST_F(FileManagerTests, PreallocateFile)
{
    std::string path = getTestPath("preallocate.dat");

    FileManager fm(path);
    fm.openForWrite();

    EXPECT_NO_THROW(fm.preallocate(1024 * 1024)); // 1MB

    EXPECT_GE(fm.size(), 1024 * 1024);
    fm.close();
}

// ========== Flush Tests ==========

TEST_F(FileManagerTests, FlushNone)
{
    std::string path = getTestPath("flush_none.dat");
    FileManager fm(path);
    fm.openForWrite();

    fm.writeFully("test", 4);
    EXPECT_NO_THROW(fm.flush(FlushMode::NONE));
    fm.close();
}

TEST_F(FileManagerTests, FlushDataOnly)
{
    std::string path = getTestPath("flush_data.dat");
    FileManager fm(path);
    fm.openForWrite();

    fm.writeFully("test", 4);
    EXPECT_NO_THROW(fm.flush(FlushMode::DATA_ONLY));
    fm.close();
}

TEST_F(FileManagerTests, FlushFullSync)
{
    std::string path = getTestPath("flush_full.dat");
    FileManager fm(path);
    fm.openForWrite();

    fm.writeFully("test", 4);
    EXPECT_NO_THROW(fm.flush(FlushMode::FULL_SYNC));
    fm.close();
}

// ========== Move Semantics Tests ==========

TEST_F(FileManagerTests, MoveConstructor)
{
    std::string path = getTestPath("move_construct.dat");

    FileManager fm1(path);
    fm1.openForWrite();
    fm1.writeFully("test", 4);

    FileManager fm2(std::move(fm1));

    EXPECT_TRUE(fm2.isOpen());
    EXPECT_FALSE(fm1.isOpen());

    fm2.writeFully(" data", 5);
    fm2.close();

    std::string contents = readFileContents(path);
    EXPECT_EQ(contents, "test data");
}

TEST_F(FileManagerTests, MoveAssignment)
{
    std::string path1 = getTestPath("move_assign1.dat");
    std::string path2 = getTestPath("move_assign2.dat");

    FileManager fm1(path1);
    fm1.openForWrite();
    fm1.writeFully("file1", 5);

    FileManager fm2(path2);
    fm2.openForWrite();
    fm2.writeFully("file2", 5);

    fm2 = std::move(fm1);

    EXPECT_TRUE(fm2.isOpen());
    EXPECT_FALSE(fm1.isOpen());
    EXPECT_EQ(fm2.path(), path1);

    fm2.close();
}

// ========== Error Handling Tests ==========

TEST_F(FileManagerTests, WriteToClosedFile)
{
    FileManager fm(getTestPath("closed.dat"));

    EXPECT_THROW(fm.writeFully("test", 4), std::runtime_error);
}

TEST_F(FileManagerTests, ReadFromClosedFile)
{
    FileManager fm(getTestPath("closed.dat"));

    Buffer buf(100);
    EXPECT_THROW(fm.readBuffer(buf, 10), std::runtime_error);
}

TEST_F(FileManagerTests, SeekOnClosedFile)
{
    FileManager fm(getTestPath("closed.dat"));

    EXPECT_THROW(fm.seek(10), std::runtime_error);
}

TEST_F(FileManagerTests, SizeOnClosedFile)
{
    FileManager fm(getTestPath("closed.dat"));

    EXPECT_THROW({size_t tmp = fm.size(); (void) tmp; }, std::runtime_error);
}

// ========== Buffer Class Tests ==========

TEST_F(FileManagerTests, BufferAppend)
{
    Buffer buf(100);

    std::string data = "Hello";
    buf.append(data.data(), data.size());

    EXPECT_EQ(buf.size(), 5);
    EXPECT_EQ(buf.remaining(), 95);

    std::string result(static_cast<const char *>(buf.data()), buf.size());
    EXPECT_EQ(result, "Hello");
}

TEST_F(FileManagerTests, BufferAutoResize)
{
    Buffer buf(10);

    std::string data(50, 'X');
    buf.append(data.data(), data.size());

    EXPECT_GE(buf.capacity(), 50);
    EXPECT_EQ(buf.size(), 50);
}

TEST_F(FileManagerTests, BufferClear)
{
    Buffer buf(100);
    buf.append("test", 4);

    EXPECT_EQ(buf.size(), 4);
    buf.clear();
    EXPECT_EQ(buf.size(), 0);
    EXPECT_EQ(buf.capacity(), 100);
}

TEST_F(FileManagerTests, BufferSetSize)
{
    Buffer buf(100);
    buf.setSize(50);

    EXPECT_EQ(buf.size(), 50);
    EXPECT_EQ(buf.remaining(), 50);

    EXPECT_THROW(buf.setSize(200), std::out_of_range);
}

TEST_F(FileManagerTests, BufferEnsureCapacity)
{
    Buffer buf(10);

    buf.ensureCapacity(100);
    EXPECT_GE(buf.capacity(), 100);

    buf.ensureCapacity(50); // Should not shrink
    EXPECT_GE(buf.capacity(), 100);
}

TEST_F(FileManagerTests, BufferMoveSemantics)
{
    Buffer buf1(100);
    buf1.append("test", 4);

    Buffer buf2(std::move(buf1));

    EXPECT_EQ(buf2.size(), 4);
    EXPECT_EQ(buf2.capacity(), 100);
    EXPECT_EQ(buf1.size(), 0);
    EXPECT_EQ(buf1.capacity(), 0);
}

// ========== New / Extended Tests ==========

TEST_F(FileManagerTests, BufferAlignedAllocation)
{
    // Test the aligned allocation factory (for DIRECT I/O scenarios)
    constexpr size_t align = 4096;
    constexpr size_t cap = 8192;

    Buffer b = Buffer::allocateAligned(cap, align);
    ASSERT_NE(b.data(), nullptr);
    auto ptr = reinterpret_cast<uintptr_t>(b.data());
    EXPECT_EQ(ptr % align, 0u);
    EXPECT_EQ(b.size(), 0);
    EXPECT_EQ(b.capacity(), cap);
}

TEST_F(FileManagerTests, PreadIntoBasic)
{
    std::string path = getTestPath("pread_into_test.dat"); {
        std::string data = "0123456789ABCDEF";
        std::ofstream ofs(path, std::ios::binary);
        ofs << data;
    }

    FileManager fm(path);
    fm.openForRead();

    // Read 6 bytes starting at offset 4 into a stack buffer
    char out[7] = {0};
    fm.preadInto(out, 6, 4);
    EXPECT_STREQ(out, "456789");

    // Ensure file position unchanged
    EXPECT_EQ(fm.tell(), 0);
    fm.close();
}

TEST_F(FileManagerTests, ManySmallWritesStress)
{
    // Stress test: write many small blocks and verify sequence correctness
    std::string path = getTestPath("many_small_writes.dat");
    constexpr int blocks = 200; // keeps runtime reasonable for CI

    {
        FileManager fm(path);
        fm.openForWrite();
        for (int i = 0; i < blocks; ++i)
        {
            std::string s = "B" + std::to_string(i) + "\n";
            fm.writeFully(s.data(), s.size());
        }
        fm.close();
    }

    // Read back sequentially
    {
        FileManager fm(path);
        fm.openForRead();
        for (int i = 0; i < blocks; ++i)
        {
            std::string expected = "B" + std::to_string(i) + "\n";
            Buffer buf(expected.size());
            fm.readBuffer(buf, expected.size());
            std::string got(static_cast<const char *>(buf.data()), buf.size());
            EXPECT_EQ(got, expected);
        }
        fm.close();
    }
}

// ========== Integration Tests ==========

TEST_F(FileManagerTests, WriteAndReadRoundtrip)
{
    std::string path = getTestPath("roundtrip.dat");
    std::string original = "Roundtrip test data with various characters: !@#$%^&*()";

    // Write
    {
        FileManager fm(path);
        fm.openForWrite();
        Buffer write_buf(100);
        write_buf.append(original.data(), original.size());
        fm.writeBuffer(write_buf);
        fm.close();
    }

    // Read
    {
        FileManager fm(path);
        fm.openForRead();
        Buffer read_buf(100);
        fm.readBuffer(read_buf, original.size());
        fm.close();

        std::string result(static_cast<const char *>(read_buf.data()), read_buf.size());
        EXPECT_EQ(result, original);
    }
}

TEST_F(FileManagerTests, MultipleWritesAndReads)
{
    std::string path = getTestPath("multiple_ops.dat"); {
        FileManager fm(path);
        fm.openForWrite();

        for (int i = 0; i < 10; ++i)
        {
            std::string data = "Block" + std::to_string(i) + "\n";
            fm.writeFully(data.data(), data.size());
        }
        fm.close();
    } {
        FileManager fm(path);
        fm.openForRead();

        for (int i = 0; i < 10; ++i)
        {
            std::string expected = "Block" + std::to_string(i) + "\n";
            Buffer buf(100);
            fm.readBuffer(buf, expected.size());

            std::string result(static_cast<const char *>(buf.data()), buf.size());
            EXPECT_EQ(result, expected);
        }
        fm.close();
    }
}

TEST_F(FileManagerTests, SizeAfterReopenReflectsOnDiskSize)
{
    const std::string path = getTestPath("size_reopen.dat"); {
        FileManager fm(path);
        fm.openForWrite();
        fm.writeFully("abcdef", 6);
        fm.close();
    } {
        FileManager fm(path);
        fm.openForRead();
        EXPECT_EQ(fm.size(), 6u);
        fm.close();
    }
}

TEST_F(FileManagerTests, PreallocateZeroIsNoop)
{
    const std::string path = getTestPath("preallocate_zero.dat");

    FileManager fm(path);
    fm.openForWrite();
    EXPECT_NO_THROW(fm.preallocate(0));
    EXPECT_EQ(fm.size(), 0u);
    fm.close();
}

TEST_F(FileManagerTests, PreadIntoBeyondEOFThrows)
{
    const std::string path = getTestPath("pread_beyond_eof.dat"); {
        std::ofstream ofs(path, std::ios::binary);
        ofs << "12345";
    }

    FileManager fm(path);
    fm.openForRead();

    char buf[4];
    EXPECT_THROW(fm.preadInto(buf, sizeof(buf), 10), std::runtime_error);

    fm.close();
}

TEST_F(FileManagerTests, PreallocateOnReadOnlyFile)
{
    const std::string path = getTestPath("preallocate_readonly.dat"); {
        std::ofstream ofs(path, std::ios::binary);
        ofs << "content";
    }

    FileManager fm(path);
    fm.openForRead();

    // Depending on implementation, this may be a no-op or throw; we simply
    // assert that it does not crash the process.
    EXPECT_NO_THROW(fm.preallocate(4096));

    fm.close();
}
