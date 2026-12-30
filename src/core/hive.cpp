#include "hive.hpp"
#include <algorithm>

namespace srum {

static std::string text(View v, bool narrow) {               // names are stored with one or two bytes for each letter
    if (!narrow) return utf16(v, 0, v.n / 2);
    Bytes wide;
    for (size_t i = 0; i < v.n; i++) { wide.push_back(v.p[i]); wide.push_back(0); }
    return utf16(wide, 0, v.n);
}

bool Hive::load(Bytes file) {
    file_ = std::move(file);
    return View(file_).u32(0) == 0x66676572 && cell(View(file_).u32(36)).u16(0) == 0x6B6E;       // "regf", and "nk" for the first key
}
// Everything in the file is in cells: a size (negative when the cell is in use), then the data.
View Hive::cell(uint32_t at) const {
    View v = View(file_).sub(4096 + size_t(at));
    int64_t size = int32_t(v.u32(0));
    if (size < 0) size = -size;
    return size < 4 ? View() : v.sub(4, size_t(size) - 4);
}
void Hive::list(uint32_t at, int depth, std::vector<uint32_t>& out) const {
    View v = cell(at);
    const uint16_t kind = v.u16(0);                          // "lf", "lh": place and hash; "li": place; "ri": more lists
    const size_t step = kind == 0x666C || kind == 0x686C ? 8 : 4;
    if (step == 4 && kind != 0x696C && kind != 0x6972) return;
    for (size_t i = 0; i < v.u16(2) && v.has(4 + i * step, 4); i++) {
        uint32_t to = v.u32(4 + i * step);
        if (kind != 0x6972) out.push_back(to); else if (depth < 4) list(to, depth + 1, out);
    }
}
std::vector<uint32_t> Hive::subkeys(uint32_t key) const {
    std::vector<uint32_t> out; View k = cell(key);
    if (k.u16(0) == 0x6B6E && k.u32(20)) list(k.u32(28), 0, out);
    return out;
}
std::string Hive::name(uint32_t key) const { View k = cell(key); return text(k.sub(76, k.u16(72)), k.u16(2) & 0x20); }

Bytes Hive::value(uint32_t key, const std::string& name) const {
    View k = cell(key), places = cell(k.u32(40));
    for (size_t i = 0; k.u16(0) == 0x6B6E && i < k.u32(36) && places.has(i * 4, 4); i++) {
        View v = cell(places.u32(i * 4));
        if (v.u16(0) != 0x6B76 || lower(text(v.sub(20, v.u16(2)), v.u16(16) & 1)) != lower(name)) continue;
        const uint32_t size = v.u32(4);
        View d = size >> 31 ? v.sub(8, std::min(size & 0x7FFFFFFF, 4u)) : cell(v.u32(8)).sub(0, size);        // short data is kept in place
        return d.n ? Bytes(d.p, d.p + d.n) : Bytes();        // shortcut: only the first 16 KB of longer data; names never need more
    }
    return {};
}
uint32_t Hive::find(const std::string& path) const {
    uint32_t at = View(file_).u32(36);
    for (size_t from = 0; at && from < path.size();) {
        size_t to = std::min(path.find('\\', from), path.size());
        const std::string part = lower(path.substr(from, to - from));
        uint32_t next = 0;
        for (uint32_t s : subkeys(at)) if (lower(name(s)) == part) { next = s; break; }
        at = next; from = to + 1;
    }
    return at;
}

}
