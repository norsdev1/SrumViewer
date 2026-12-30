// Bounds-checked reading of little-endian data, and text conversion. Text in src/core is UTF-8.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace srum {

typedef std::vector<uint8_t> Bytes;

struct View {                        // part of a buffer; reading past the end gives zeros
    const uint8_t* p = nullptr; size_t n = 0;
    View() {}
    View(const uint8_t* d, size_t len) : p(d), n(len) {}
    View(const Bytes& b) : p(b.data()), n(b.size()) {}
    bool has(size_t at, size_t len) const { return at <= n && len <= n - at; }
    View sub(size_t at, size_t len = SIZE_MAX) const { return at >= n ? View() : View(p + at, len < n - at ? len : n - at); }
    template <class T> T num(size_t at) const { T v{}; if (has(at, sizeof(T))) memcpy(&v, p + at, sizeof(T)); return v; }
    uint8_t u8(size_t at) const { return num<uint8_t>(at); }
    uint16_t u16(size_t at) const { return num<uint16_t>(at); }
    uint32_t u32(size_t at) const { return num<uint32_t>(at); }
};

std::string utf16(View v, size_t at, size_t chars);           // stops at a zero character
std::string utf16z(View v, size_t at);                        // up to the zero character or the end
std::string lower(std::string s);                             // ASCII letters only
std::string hex(uint64_t v, int digits);
bool saneTime(uint64_t filetime);                             // between 1980 and 2100

}
