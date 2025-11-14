#pragma  once

class IBuffer
{
public:
    virtual ~IBuffer() = default;

    virtual void *data() = 0;

    [[nodiscard]] virtual const void *data() const = 0;

    virtual byte *byteData() = 0;

    [[nodiscard]] virtual const byte *byteData() const = 0;

    [[nodiscard]] virtual bool empty() const = 0;

    [[nodiscard]] virtual size_t size() const = 0;

    [[nodiscard]] virtual size_t capacity() const = 0;

    [[nodiscard]] virtual size_t remaining() const = 0;

    virtual void setSize(size_t sz) = 0;

    virtual void clear() = 0;

    virtual void resize(size_t new_capacity) = 0;

    virtual void append(const void *src, size_t len) = 0;

    virtual void ensureCapacity(size_t required) = 0;
};

class Buffer final : public IBuffer
{
public:
    Buffer() : data_(nullptr), size_(0), capacity_(0), owned_(false), alignment_(0)
    {
    }

    explicit Buffer(const size_t capacity) : data_(::operator new(capacity)), size_(0), capacity_(capacity), owned_(true), alignment_(0)
    {
    }

    // Wrap existing memory (non-owning)
    explicit Buffer(void *data, const size_t size, const size_t capacity) : data_(data), size_(size), capacity_(capacity), owned_(false), alignment_(0)
    {
    }

    // Wrap existing memory (non-owning, size == capacity)
    Buffer(void *data, const size_t size) : data_(data), size_(size), capacity_(size), owned_(false), alignment_(0)
    {
    }

    // Allocate an aligned, owned buffer. Throws on allocation failure.
    static Buffer allocateAligned(const size_t capacity, const size_t alignment)
    {
        void *ptr = nullptr;
        const int rc = posix_memalign(&ptr, alignment, capacity);
        if (rc != 0 || ptr == nullptr) throw std::bad_alloc();

        Buffer b;
        b.data_ = ptr;
        b.size_ = 0;
        b.capacity_ = capacity;
        b.owned_ = true;
        b.alignment_ = alignment;

        return b;
    }

    ~Buffer() override
    {
        if (owned_ && data_)
        {
            if (alignment_ != 0)
            {
                // allocated via posix_memalign -> free
                free(data_);
            }
            else
            {
                ::operator delete(data_);
            }
        }
    }

    Buffer(const Buffer &) = delete;

    Buffer &operator=(const Buffer &) = delete;

    Buffer(Buffer &&o) noexcept : data_(o.data_), size_(o.size_), capacity_(o.capacity_), owned_(o.owned_), alignment_(o.alignment_)
    {
        o.data_ = nullptr;
        o.size_ = 0;
        o.capacity_ = 0;
        o.owned_ = false;
        o.alignment_ = 0;
    }

    Buffer &operator=(Buffer &&o) noexcept
    {
        if (this != &o)
        {
            if (owned_ && data_)
            {
                if (alignment_ != 0) free(data_);
                else ::operator delete(data_);
            }
            data_ = o.data_;
            size_ = o.size_;
            capacity_ = o.capacity_;
            owned_ = o.owned_;
            alignment_ = o.alignment_;
            o.data_ = nullptr;
            o.size_ = 0;
            o.capacity_ = 0;
            o.owned_ = false;
            o.alignment_ = 0;
        }
        return *this;
    }

    void *data() override { return data_; }
    [[nodiscard]] const void *data() const override { return data_; }

    byte *byteData() override { return static_cast<byte *>(data_); }
    [[nodiscard]] const byte *byteData() const override { return static_cast<const byte *>(data_); }

    template<typename T> T *as() { return static_cast<T *>(data_); }

    template<typename T> const T *as() const { return static_cast<const T *>(data_); }

    [[nodiscard]] bool empty() const override { return size_ == 0; }
    [[nodiscard]] size_t size() const override { return size_; }
    [[nodiscard]] size_t capacity() const override { return capacity_; }
    [[nodiscard]] size_t remaining() const override { return capacity_ - size_; }

    void setSize(const size_t sz) override
    {
        if (sz > capacity_) throw std::out_of_range("Buffer::setSize exceeds capacity");
        size_ = sz;
    }

    void clear() override { size_ = 0; }

    void resize(const size_t new_capacity) override
    {
        if (!owned_) throw std::runtime_error("Cannot resize non-owned buffer");
        void *new_data = nullptr;
        if (alignment_ != 0)
        {
            // preserve alignment for owned aligned buffers
            if (posix_memalign(&new_data, alignment_, new_capacity) != 0 || new_data == nullptr) throw std::bad_alloc();
        }
        else
        {
            new_data = ::operator new(new_capacity);
        }
        if (data_)
        {
            std::memcpy(new_data, data_, std::min(size_, new_capacity));
            if (alignment_ != 0) free(data_);
            else ::operator delete(data_);
        }
        data_ = new_data;
        capacity_ = new_capacity;
        size_ = std::min(size_, new_capacity);
    }

    void append(const void *src, const size_t len) override
    {
        if (size_ + len > capacity_)
        {
            if (!owned_) throw std::out_of_range("Buffer overflow");
            resize(std::max(capacity_ * 2, size_ + len));
        }
        std::memcpy(static_cast<byte *>(data_) + size_, src, len);
        size_ += len;
    }

    void ensureCapacity(const size_t required) override
    {
        if (capacity_ < required)
        {
            resize(required);
        }
    }

private:
    void *data_;
    size_t size_;
    size_t capacity_;
    bool owned_;
    // if non-zero, memory was allocated via posix_memalign and must be freed with free()
    size_t alignment_;
};
