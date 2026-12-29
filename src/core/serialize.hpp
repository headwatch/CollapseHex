#pragma once

#include "core/math.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ch {

class ByteWriter {
public:
    void u8(uint8_t v) { buf_.push_back(v); }
    void i8(int8_t v) { buf_.push_back(static_cast<uint8_t>(v)); }
    void u16(uint16_t v) {
        buf_.push_back(static_cast<uint8_t>(v & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) buf_.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    }
    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) buf_.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    }
    void f32(float v) {
        uint32_t u = 0;
        std::memcpy(&u, &v, sizeof(u));
        u32(u);
    }
    void vec3(const Vec3& v) { f32(v.x); f32(v.y); f32(v.z); }
    void color4(const Color4& c) { f32(c.r); f32(c.g); f32(c.b); f32(c.a); }
    void str(const std::string& s) {
        uint16_t len = static_cast<uint16_t>(std::min<size_t>(s.size(), 65535));
        u16(len);
        buf_.insert(buf_.end(), s.begin(), s.begin() + len);
    }
    void bytes(const uint8_t* ptr, size_t n) {
        buf_.insert(buf_.end(), ptr, ptr + n);
    }
    const std::vector<uint8_t>& data() const { return buf_; }
    std::vector<uint8_t>& data_mut() { return buf_; }
    void clear() { buf_.clear(); }

private:
    std::vector<uint8_t> buf_;
};

class ByteReader {
public:
    ByteReader(const uint8_t* ptr, size_t size) : ptr_(ptr), size_(size) {}

    bool ok() const { return ok_; }
    size_t pos() const { return pos_; }
    size_t remaining() const { return size_ >= pos_ ? size_ - pos_ : 0; }

    uint8_t u8() {
        if (pos_ + 1 > size_) { ok_ = false; return 0; }
        return ptr_[pos_++];
    }
    uint16_t u16() {
        if (pos_ + 2 > size_) { ok_ = false; return 0; }
        uint16_t v = static_cast<uint16_t>(ptr_[pos_]) |
                     (static_cast<uint16_t>(ptr_[pos_ + 1]) << 8);
        pos_ += 2;
        return v;
    }
    uint32_t u32() {
        if (pos_ + 4 > size_) { ok_ = false; return 0; }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= (static_cast<uint32_t>(ptr_[pos_ + i]) << (i * 8));
        pos_ += 4;
        return v;
    }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    uint64_t u64() {
        if (pos_ + 8 > size_) { ok_ = false; return 0; }
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(ptr_[pos_ + i]) << (i * 8));
        pos_ += 8;
        return v;
    }
    float f32() {
        uint32_t u = u32();
        float f = 0.0f;
        std::memcpy(&f, &u, sizeof(f));
        return f;
    }
    Vec3 vec3() { return {f32(), f32(), f32()}; }
    Color4 color4() { return {f32(), f32(), f32(), f32()}; }
    std::string str() {
        uint16_t len = u16();
        if (!ok_ || pos_ + len > size_) { ok_ = false; return {}; }
        std::string s(reinterpret_cast<const char*>(ptr_ + pos_), len);
        pos_ += len;
        return s;
    }
    bool read_bytes(uint8_t* dst, size_t n) {
        if (pos_ + n > size_) { ok_ = false; return false; }
        std::memcpy(dst, ptr_ + pos_, n);
        pos_ += n;
        return true;
    }

private:
    const uint8_t* ptr_;
    size_t size_;
    size_t pos_ = 0;
    bool ok_ = true;
};

// Standard IEEE CRC-32 checksum (used for .collex integrity checks)
inline uint32_t crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

} // namespace ch
