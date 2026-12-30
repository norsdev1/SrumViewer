#include "bytes.hpp"
#include <cstdio>

namespace srum {

static void put(std::string& s, uint32_t c) {
    if (c < 0x80) s += char(c);
    else if (c < 0x800) { s += char(0xC0 | c >> 6); s += char(0x80 | (c & 63)); }
    else if (c < 0x10000) { s += char(0xE0 | c >> 12); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); }
    else { s += char(0xF0 | c >> 18); s += char(0x80 | (c >> 12 & 63)); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); }
}
std::string utf16(View v, size_t at, size_t chars) {
    std::string s;
    for (size_t i = 0; i < chars && v.has(at + i * 2, 2); i++) {
        uint32_t c = v.u16(at + i * 2);
        if (!c) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < chars) {
            uint32_t d = v.u16(at + i * 2 + 2);
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i++; }
        }
        put(s, c >= 0xD800 && c < 0xE000 ? 0xFFFD : c);
    }
    return s;
}
std::string utf16z(View v, size_t at) { return utf16(v, at, v.n / 2); }

std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }
std::string hex(uint64_t v, int digits) { char t[24]; snprintf(t, sizeof t, "%0*llx", digits, (unsigned long long)v); return t; }
bool saneTime(uint64_t t) { return t >= 119600064000000000ULL && t < 157766016000000000ULL; }

}
