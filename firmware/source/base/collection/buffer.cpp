#include <base/collection/buffer.h>

#include <base/diagnostics/abort.h>
#include <base/memory/allocator.h>

namespace base::collection {

/** @brief Creates an empty buffer with no storage. */
LinearBuffer::LinearBuffer() noexcept :
    m_data(nullptr), m_buffer_size(0), m_data_size(0)
{}

/** @brief Creates an empty buffer with `buffer_size` bytes of storage. */
LinearBuffer::LinearBuffer(base::types::U32 buffer_size) noexcept :
    m_data(nullptr), m_buffer_size(0), m_data_size(0)
{
    resize_buffer(buffer_size, false);
}

/** @brief Copies the source's storage and used length. */
LinearBuffer::LinearBuffer(const LinearBuffer &other) noexcept :
    m_data(nullptr), m_buffer_size(0), m_data_size(0)
{
    // Allocate the same capacity, then copy the source storage and length.
    resize_buffer(other.m_buffer_size, false);
    if (m_data != nullptr) {
        for (base::types::U32 index = 0; index < other.m_buffer_size; ++index) {
            m_data[index] = other.m_data[index];
        }
        m_data_size = other.m_data_size;
    }
}

/** @brief Steals the source's storage and leaves it empty. */
LinearBuffer::LinearBuffer(LinearBuffer &&other) noexcept :
    m_data(other.m_data), m_buffer_size(other.m_buffer_size),
    m_data_size(other.m_data_size)
{
    other.m_data        = nullptr;
    other.m_buffer_size = 0;
    other.m_data_size   = 0;
}

/** @brief Frees the owned storage. */
LinearBuffer::~LinearBuffer() noexcept
{
    if (m_data != nullptr) {
        base::memory::deallocate(m_data);
    }
}

/** @brief Copies the source's storage and used length. */
LinearBuffer &LinearBuffer::operator=(const LinearBuffer &other) noexcept
{
    if (this == &other) {
        return *this;
    }

    // Match the source capacity, then copy the source storage and length.
    resize_buffer(other.m_buffer_size, false);
    if (m_data != nullptr) {
        for (base::types::U32 index = 0; index < other.m_buffer_size; ++index) {
            m_data[index] = other.m_data[index];
        }
        m_data_size = other.m_data_size;
    }
    return *this;
}

/** @brief Frees this storage, then steals the source's storage. */
LinearBuffer &LinearBuffer::operator=(LinearBuffer &&other) noexcept
{
    if (this == &other) {
        return *this;
    }

    // Release this storage before taking the source's.
    if (m_data != nullptr) {
        base::memory::deallocate(m_data);
    }

    // Steal the source storage and leave it empty.
    m_data              = other.m_data;
    m_buffer_size       = other.m_buffer_size;
    m_data_size         = other.m_data_size;
    other.m_data        = nullptr;
    other.m_buffer_size = 0;
    other.m_data_size   = 0;
    return *this;
}

/** @brief Changes the capacity. */
void LinearBuffer::resize_buffer(base::types::U32 buffer_size,
                                 bool             copy) noexcept
{
    // Handle capacity unchanged: clear data when not copying.
    if (buffer_size == m_buffer_size) {
        if (! copy) {
            for (base::types::U32 index = 0; index < m_buffer_size; ++index) {
                m_data[index] = static_cast<base::types::Byte>(0);
            }
            m_data_size = 0;
        }
        return;
    }

    // Allocate zeroed storage for the new capacity.
    base::types::Byte *new_data = nullptr;
    if (buffer_size > 0) {
        new_data = static_cast<base::types::Byte *>(
            base::memory::allocate(buffer_size));
        for (base::types::U32 index = 0; index < buffer_size; ++index) {
            new_data[index] = static_cast<base::types::Byte>(0);
        }
    }

    // Preserve the prefix that still fits when requested.
    if (copy && m_data != nullptr) {
        base::types::U32 keep
            = m_data_size < buffer_size ? m_data_size : buffer_size;
        for (base::types::U32 index = 0; index < keep; ++index) {
            new_data[index] = m_data[index];
        }
    }

    // Replace the old storage and clamp or clear the used length.
    if (m_data != nullptr) {
        base::memory::deallocate(m_data);
    }
    m_data        = new_data;
    m_buffer_size = buffer_size;
    if (copy) {
        m_data_size = m_data_size < buffer_size ? m_data_size : buffer_size;
    } else {
        m_data_size = 0;
    }
}

/** @brief Changes the used length inside the capacity. */
void LinearBuffer::resize_data(base::types::U32 data_size) noexcept
{
    if (data_size > m_buffer_size) {
        base::diagnostics::abort();
    }
    m_data_size = data_size;
}

/** @brief Appends one byte when room remains. */
base::types::Size LinearBuffer::write(base::types::Byte value) noexcept
{
    if (m_data_size >= m_buffer_size) {
        return 0;
    }
    m_data[m_data_size] = value;
    ++m_data_size;
    return 1;
}

/** @brief Appends as many bytes as fit. */
base::types::Size
    LinearBuffer::write(Span<const base::types::Byte> bytes) noexcept
{
    // Copy the longest prefix of the span that fits.
    base::types::U32  remaining = m_buffer_size - m_data_size;
    base::types::Size count
        = bytes.size() < remaining ? bytes.size() : remaining;
    for (base::types::Size index = 0; index < count; ++index) {
        m_data[m_data_size + static_cast<base::types::U32>(index)]
            = bytes[static_cast<base::types::U32>(index)];
    }
    m_data_size += static_cast<base::types::U32>(count);
    return count;
}

/** @brief Reports that no commit is pending. */
bool LinearBuffer::flush() noexcept
{
    return true;
}

/** @brief Returns the mutable storage start. */
base::types::Byte *LinearBuffer::data() noexcept
{
    return m_data;
}

/** @brief Returns the const storage start. */
const base::types::Byte *LinearBuffer::data() const noexcept
{
    return m_data;
}

/** @brief Returns the capacity. */
base::types::U32 LinearBuffer::buffer_size() const noexcept
{
    return m_buffer_size;
}

/** @brief Returns the used length. */
base::types::U32 LinearBuffer::data_size() const noexcept
{
    return m_data_size;
}

/** @brief Reports whether the used length is zero. */
bool LinearBuffer::empty() const noexcept
{
    return m_data_size == 0;
}

/** @brief Views the used bytes as mutable memory. */
LinearBuffer::operator Span<base::types::Byte>() noexcept
{
    return Span<base::types::Byte>(m_data, m_data_size);
}

/** @brief Views the used bytes as const memory. */
LinearBuffer::operator Span<const base::types::Byte>() const noexcept
{
    return Span<const base::types::Byte>(m_data, m_data_size);
}

/** @brief Creates an empty string with no storage. */
String::String() noexcept : m_buffer() {}

/** @brief Creates an empty string with `capacity` bytes of storage. */
String::String(base::types::U32 capacity) noexcept : m_buffer(capacity) {}

/** @brief Creates a string holding a copy of `text`. */
String::String(StringView text) noexcept : m_buffer(text.size())
{
    append(text);
}

/** @brief Copies the source's capacity and text. */
String::String(const String &other) noexcept : m_buffer(other.m_buffer) {}

/** @brief Steals the source's storage and leaves it empty. */
String::String(String &&other) noexcept :
    m_buffer(static_cast<LinearBuffer &&>(other.m_buffer))
{}

/** @brief Frees the owned storage. */
String::~String() noexcept = default;

/** @brief Copies the source's capacity and text. */
String &String::operator=(const String &other) noexcept
{
    if (this != &other) {
        m_buffer = other.m_buffer;
    }
    return *this;
}

/** @brief Frees this storage, then steals the source's storage. */
String &String::operator=(String &&other) noexcept
{
    if (this != &other) {
        m_buffer = static_cast<LinearBuffer &&>(other.m_buffer);
    }
    return *this;
}

/** @brief Replaces the whole text with `text`. */
String &String::operator=(StringView text) noexcept
{
    clear();
    append(text);
    return *this;
}

/** @brief Changes the capacity. */
void String::resize_buffer(base::types::U32 capacity, bool copy) noexcept
{
    m_buffer.resize_buffer(capacity, copy);
}

/** @brief Sets the used length to zero. */
void String::clear() noexcept
{
    m_buffer.resize_data(0);
}

/** @brief Appends one character. */
void String::append(char value) noexcept
{
    if (m_buffer.write(static_cast<base::types::Byte>(value)) != 1) {
        base::diagnostics::abort();
    }
}

/** @brief Appends a text view. */
void String::append(StringView text) noexcept
{
    // Reject text that would exceed the fixed capacity.
    if (text.size() > capacity() - size()) {
        base::diagnostics::abort();
    }

    // Append one character at a time.
    for (base::types::U32 index = 0; index < text.size(); ++index) {
        append(text[index]);
    }
}

/** @brief Returns the text start. */
const char *String::data() const noexcept
{
    return reinterpret_cast<const char *>(m_buffer.data());
}

/** @brief Returns the used length. */
base::types::U32 String::size() const noexcept
{
    return m_buffer.data_size();
}

/** @brief Returns the storage capacity. */
base::types::U32 String::capacity() const noexcept
{
    return m_buffer.buffer_size();
}

/** @brief Reports whether the used length is zero. */
bool String::empty() const noexcept
{
    return m_buffer.empty();
}

/** @brief Views the used text without allocating. */
StringView String::view() const noexcept
{
    return StringView(data(), size());
}

/** @brief Creates an empty ring with no storage. */
RingBuffer::RingBuffer() noexcept :
    m_data(nullptr), m_capacity(0), m_read(0), m_write(0), m_used(0)
{}

/** @brief Creates an empty ring with `buffer_size` bytes of storage. */
RingBuffer::RingBuffer(base::types::U32 buffer_size) noexcept :
    m_data(nullptr), m_capacity(0), m_read(0), m_write(0), m_used(0)
{
    // Allocate zeroed storage when a capacity is requested.
    if (buffer_size > 0) {
        m_data = static_cast<base::types::Byte *>(
            base::memory::allocate(buffer_size));
        m_capacity = buffer_size;
        for (base::types::U32 index = 0; index < buffer_size; ++index) {
            m_data[index] = static_cast<base::types::Byte>(0);
        }
    }
}

/** @brief Steals the source's storage and leaves it empty. */
RingBuffer::RingBuffer(RingBuffer &&other) noexcept :
    m_data(other.m_data), m_capacity(other.m_capacity), m_read(other.m_read),
    m_write(other.m_write), m_used(other.m_used)
{
    other.m_data     = nullptr;
    other.m_capacity = 0;
    other.m_read     = 0;
    other.m_write    = 0;
    other.m_used     = 0;
}

/** @brief Frees the owned storage. */
RingBuffer::~RingBuffer() noexcept
{
    if (m_data != nullptr) {
        base::memory::deallocate(m_data);
    }
}

/** @brief Frees this storage, then steals the source's storage. */
RingBuffer &RingBuffer::operator=(RingBuffer &&other) noexcept
{
    if (this == &other) {
        return *this;
    }

    // Release this storage before taking the source's.
    if (m_data != nullptr) {
        base::memory::deallocate(m_data);
    }

    // Steal the source storage and leave it empty.
    m_data           = other.m_data;
    m_capacity       = other.m_capacity;
    m_read           = other.m_read;
    m_write          = other.m_write;
    m_used           = other.m_used;
    other.m_data     = nullptr;
    other.m_capacity = 0;
    other.m_read     = 0;
    other.m_write    = 0;
    other.m_used     = 0;
    return *this;
}

/** @brief Discards all stored bytes. */
void RingBuffer::clear() noexcept
{
    m_read  = 0;
    m_write = 0;
    m_used  = 0;
}

/** @brief Returns the storage capacity. */
base::types::U32 RingBuffer::capacity() const noexcept
{
    return m_capacity;
}

/** @brief Returns the stored byte count. */
base::types::U32 RingBuffer::used() const noexcept
{
    return m_used;
}

/** @brief Returns the free byte count. */
base::types::U32 RingBuffer::free() const noexcept
{
    return m_capacity - m_used;
}

/** @brief Reports the next byte without consuming it. */
base::types::S32 RingBuffer::peek() noexcept
{
    if (m_used == 0) {
        return -1;
    }
    return static_cast<base::types::S32>(
        static_cast<unsigned char>(m_data[m_read]));
}

/** @brief Consumes one byte. */
base::types::S32 RingBuffer::read_byte() noexcept
{
    if (m_used == 0) {
        return -1;
    }

    // Read the byte at the cursor.
    const base::types::S32 value = static_cast<base::types::S32>(
        static_cast<unsigned char>(m_data[m_read]));

    // Advance the read cursor and wrap at the storage end.
    ++m_read;
    if (m_read == m_capacity) {
        m_read = 0;
    }
    --m_used;
    return value;
}

/** @brief Copies available bytes into `out`. */
base::types::Size RingBuffer::read(Span<base::types::Byte> out) noexcept
{
    // Copy up to the available or requested byte count.
    base::types::Size count = out.size() < m_used ? out.size() : m_used;
    for (base::types::Size index = 0; index < count; ++index) {
        out[static_cast<base::types::U32>(index)]
            = static_cast<base::types::Byte>(read_byte());
    }
    return count;
}

/** @brief Reads one line without waiting. */
base::types::S32 RingBuffer::read_line(Span<base::types::Byte> out) noexcept
{
    // Reject an empty output or empty ring.
    if (out.empty() || m_used == 0) {
        return 0;
    }

    // Scan from the read cursor for the next newline.
    base::types::U32 newline_index = 0;
    bool             has_newline   = false;
    for (base::types::U32 index = 0; index < m_used; ++index) {
        base::types::U32 position = m_read + index;
        if (position >= m_capacity) {
            position -= m_capacity;
        }
        if (static_cast<unsigned char>(m_data[position]) == '\n') {
            newline_index = index;
            has_newline   = true;
            break;
        }
    }

    // Compute content length (dropping a trailing CR) and consumed bytes.
    base::types::U32 content_size = 0;
    base::types::U32 consume_size = 0;
    if (has_newline) {
        content_size = newline_index;
        if (content_size > 0) {
            base::types::U32 previous = m_read + content_size - 1;
            if (previous >= m_capacity) {
                previous -= m_capacity;
            }
            if (static_cast<unsigned char>(m_data[previous]) == '\r') {
                --content_size;
            }
        }
        consume_size = newline_index + 1;
    } else {
        // Without a newline, wait until a full output span is available.
        if (m_used < out.size()) {
            return 0;
        }
        content_size = static_cast<base::types::U32>(out.size());
        consume_size = content_size;
    }

    // Return the complete line when it fits in the destination.
    if (has_newline && content_size <= out.size()) {
        for (base::types::U32 index = 0; index < content_size; ++index) {
            base::types::U32 position = m_read + index;
            if (position >= m_capacity) {
                position -= m_capacity;
            }
            out[index] = m_data[position];
        }
        m_read += consume_size;
        if (m_read >= m_capacity) {
            m_read -= m_capacity;
        }
        m_used -= consume_size;
        return static_cast<base::types::S32>(content_size);
    }

    // Otherwise return a partial buffer of available bytes.
    base::types::U32 copy_size = static_cast<base::types::U32>(out.size());
    for (base::types::U32 index = 0; index < copy_size; ++index) {
        out[index] = static_cast<base::types::Byte>(read_byte());
    }
    return static_cast<base::types::S32>(copy_size);
}

/** @brief Appends one byte when room remains. */
base::types::Size RingBuffer::write(base::types::Byte value) noexcept
{
    if (m_used >= m_capacity) {
        return 0;
    }
    m_data[m_write] = value;
    ++m_write;
    if (m_write == m_capacity) {
        m_write = 0;
    }
    ++m_used;
    return 1;
}

/** @brief Appends as many bytes as fit. */
base::types::Size
    RingBuffer::write(Span<const base::types::Byte> bytes) noexcept
{
    // Copy the longest prefix of the span that fits.
    base::types::Size count = bytes.size() < free() ? bytes.size() : free();
    for (base::types::Size index = 0; index < count; ++index) {
        write(bytes[static_cast<base::types::U32>(index)]);
    }
    return count;
}

/** @brief Reports that no commit is pending. */
bool RingBuffer::flush() noexcept
{
    return true;
}

} // namespace base::collection
