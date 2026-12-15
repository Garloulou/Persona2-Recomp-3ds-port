#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace p2_psp {

class BinaryWriter {
public:
    void reserve(std::size_t bytes) { buffer_.reserve(bytes); }

    template <typename T>
    void write_pod(const T &value) {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto *raw = reinterpret_cast<const std::uint8_t *>(&value);
        buffer_.insert(buffer_.end(), raw, raw + sizeof(T));
    }

    void write_bool(bool value) { write_pod<std::uint8_t>(value ? 1u : 0u); }

    void write_bytes(const void *data, std::size_t size) {
        if (size == 0u) return;
        const auto *raw = static_cast<const std::uint8_t *>(data);
        buffer_.insert(buffer_.end(), raw, raw + size);
    }

    void write_blob(const std::vector<std::uint8_t> &bytes) {
        write_pod<std::uint64_t>(bytes.size());
        write_bytes(bytes.data(), bytes.size());
    }

    void write_string(const std::string &text) {
        write_pod<std::uint32_t>(static_cast<std::uint32_t>(text.size()));
        write_bytes(text.data(), text.size());
    }

    [[nodiscard]] const std::vector<std::uint8_t> &data() const noexcept { return buffer_; }
    [[nodiscard]] std::vector<std::uint8_t> take() noexcept { return std::move(buffer_); }

private:
    std::vector<std::uint8_t> buffer_;
};

class BinaryReader {
public:
    BinaryReader(const std::uint8_t *data, std::size_t size) noexcept : data_(data), size_(size) {}

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return size_ - offset_; }

    template <typename T>
    bool read_pod(T &out) noexcept {
        static_assert(std::is_trivially_copyable_v<T>);
        if (!ok_ || remaining() < sizeof(T)) {
            ok_ = false;
            return false;
        }
        std::memcpy(&out, data_ + offset_, sizeof(T));
        offset_ += sizeof(T);
        return true;
    }

    bool read_bool(bool &out) noexcept {
        std::uint8_t v = 0u;
        if (!read_pod(v)) return false;
        out = (v != 0u);
        return true;
    }

    bool read_bytes(void *dst, std::size_t size) noexcept {
        if (!ok_ || remaining() < size) {
            ok_ = false;
            return false;
        }
        if (size > 0u) std::memcpy(dst, data_ + offset_, size);
        offset_ += size;
        return true;
    }

    bool read_blob(std::vector<std::uint8_t> &out, std::size_t max_bytes = 128u * 1024u * 1024u) {
        std::uint64_t len = 0u;
        if (!read_pod(len) || len > max_bytes || remaining() < len) {
            ok_ = false;
            return false;
        }
        out.resize(static_cast<std::size_t>(len));
        return read_bytes(out.data(), out.size());
    }

    bool read_string(std::string &out, std::size_t max_len = 1u << 20u) {
        std::uint32_t len = 0u;
        if (!read_pod(len) || len > max_len || remaining() < len) {
            ok_ = false;
            return false;
        }
        out.resize(len);
        return read_bytes(out.data(), len);
    }

private:
    const std::uint8_t *data_{};
    std::size_t size_{};
    std::size_t offset_{};
    bool ok_{true};
};

} // namespace p2_psp
