#include "ese.hpp"
#include <algorithm>

namespace ese {

static const uint32_t LEAF = 2;                               // page flag

const Column* Table::column(const std::string& n) const { for (auto& c : columns) if (c.name == n) return &c; return nullptr; }

static int fixedSize(int type) {
    switch (type) {
        case Bit: case UByte: return 1;
        case Short: case UShort: return 2;
        case Long: case ULong: case Single: return 4;
        case Currency: case Double: case DateTime: case LongLong: case ULongLong: return 8;
        case GuidType: return 16;
    }
    return 0;
}
static uint64_t logTime(View v, size_t at) {                 // seconds, minutes, hours, day, month, year - 1900
    int y = v.u8(at + 5) + 1900, m = v.u8(at + 4), d = v.u8(at + 3);
    if (m < 1 || m > 12 || d < 1 || d > 31) return 0;
    y -= m <= 2;                                             // days since 1601-01-01
    int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097LL + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468 + 134774;
    return uint64_t(days * 86400 + v.u8(at + 2) * 3600 + v.u8(at + 1) * 60 + v.u8(at)) * 10000000ULL;
}

bool Database::open(Bytes file, std::string& error) {
    file_ = std::move(file); tables_.clear(); longValues_.clear(); damaged_ = 0;
    View h(file_);
    if (h.u32(4) != 0x89ABCDEF) {                            // the second page is a copy of the header
        size_t copy = 0;
        for (size_t s : { 4096, 8192, 2048, 16384, 32768 }) if (h.u32(s + 4) == 0x89ABCDEF && h.u32(s + 236) == s) { copy = s; break; }
        if (!copy) { error = file_.empty() ? "The file is empty" : "This is not a SRUM database"; return false; }
        h = h.sub(copy); damaged_++;
    }
    header_.pageSize = h.u32(236) ? h.u32(236) : 4096;
    header_.state = int(h.u32(52));
    header_.created = logTime(h, 28);
    if (header_.pageSize < 2048 || header_.pageSize > 32768 || (header_.pageSize & (header_.pageSize - 1))) { error = "The header of the database is damaged"; return false; }
    headSize_ = header_.pageSize > 8192 ? 80 : 40;
    if (!readCatalog(4) && !readCatalog(24)) { error = "The list of tables in the database is damaged"; return false; }   // 24: the copy of the catalog
    return true;
}

View Database::page(uint32_t n) const { return n ? View(file_).sub((size_t(n) + 1) * header_.pageSize, header_.pageSize) : View(); }

// A page has a list of nodes at its end. Node 0 holds the start of the keys on the page.
std::vector<Database::Node> Database::nodes(View p) const {
    std::vector<Node> out;
    if (p.n != header_.pageSize) return out;
    const bool big = p.n > 8192; const uint16_t mask = big ? 0x7FFF : 0x1FFF;
    size_t count = std::min<size_t>(p.u16(34) & 0xFFF, (p.n - headSize_) / 4);
    Bytes common;
    for (size_t i = 0; i < count; i++) {
        size_t tag = p.n - 4 * (i + 1), len = p.u16(tag) & mask, at = p.u16(tag + 2);
        int f = int(at >> 13); at = (at & mask) + headSize_;
        if (!p.has(at, len) || at + len > p.n - 4 * count) continue;
        View d = p.sub(at, len);
        if (!i) { common.assign(d.p, d.p + d.n); continue; }
        if (len < 2) continue;
        if (big) f = d.u16(0) >> 13;                         // big pages keep the flags in the node
        if (f & 2) continue;                                 // deleted
        Node n;
        size_t pos = 0, shared = 0;
        if (f & 4) { shared = d.u16(0) & mask; pos = 2; }
        size_t own = d.u16(pos) & mask; pos += 2;
        if (!d.has(pos, own) || shared > common.size()) continue;
        n.key.assign(common.begin(), common.begin() + shared);
        n.key.insert(n.key.end(), d.p + pos, d.p + pos + own);
        n.data = d.sub(pos + own);
        out.push_back(std::move(n));
    }
    return out;
}

void Database::walk(uint32_t number, uint32_t object, std::vector<bool>& seen, const std::function<void(const Node&)>& each) {
    std::vector<uint32_t> todo{ number };                    // a branch lists its pages in order
    while (!todo.empty()) {
        uint32_t n = todo.back(); todo.pop_back();
        View p = page(n);
        if (p.n != header_.pageSize || n >= seen.size() || p.u32(24) != object) { damaged_++; continue; }
        if (seen[n]) continue;
        seen[n] = true;
        auto list = nodes(p);
        if (p.u32(36) & LEAF) { for (auto& x : list) each(x); continue; }
        for (size_t i = list.size(); i--;) if (list[i].data.n >= 4) todo.push_back(list[i].data.u32(0));
    }
}

bool Database::readCatalog(uint32_t first) {
    std::map<uint32_t, Table> found; std::vector<bool> seen(file_.size() / header_.pageSize);
    walk(first, page(first).u32(24), seen, [&](const Node& n) {
        View r = n.data;                                     // table, kind, id, type or page, size
        uint32_t table = r.u32(4), id = r.u32(10), what = r.u32(14);
        int kind = r.u16(8);
        size_t var = r.u16(2), names = var + 2 * size_t(std::max(0, r.u8(1) - 127));
        std::string name((const char*)r.sub(names, r.u16(var) & 0x7FFF).p, r.sub(names, r.u16(var) & 0x7FFF).n);
        Table& t = found[table];
        if (kind == 1) { t.name = name; t.object = table; t.page = what; }
        else if (kind == 2 && id && id < 65536 && r.u32(18) < 65536) { Column c; c.id = int(id); c.type = int(what); c.name = name; c.size = fixedSize(c.type) ? fixedSize(c.type) : int(r.u32(18)); t.columns.push_back(c); }
        else if (kind == 4) t.longPage = what;
    });
    for (auto& t : found) if (!t.second.name.empty() && t.second.page) {
        std::sort(t.second.columns.begin(), t.second.columns.end(), [](const Column& a, const Column& b) { return a.id < b.id; });
        size_t at = 4;
        for (auto& c : t.second.columns) if (c.id < 128) { c.at = at; at += size_t(c.size); }
        tables_.push_back(std::move(t.second));
    }
    return !tables_.empty();
}

void Database::records(const Table& t, const std::function<void(View)>& each) {
    std::vector<bool> seen(file_.size() / header_.pageSize);
    walk(t.page, t.object, seen, [&](const Node& n) { each(n.data); });
}

Value Database::value(const Table& t, const Column& c, View r) {
    Value v; View d;
    size_t var = r.u16(2);
    if (r.n < 4 || var > r.n) return v;
    if (c.id < 128) {
        if (c.id > r.u8(0)) return v;
        size_t nulls = var - std::min<size_t>(var, (r.u8(0) + 7) / 8);
        if (r.u8(nulls + (c.id - 1) / 8) >> ((c.id - 1) % 8) & 1 || c.at + size_t(c.size) > nulls) return v;
        d = r.sub(c.at, size_t(c.size));
    } else {
        int count = std::max(0, r.u8(1) - 127);
        size_t data = var + 2 * size_t(count);
        if (c.id < 256) {
            int i = c.id - 128;
            if (i >= count || r.u16(var + 2 * i) & 0x8000) return v;
            size_t from = i ? r.u16(var + 2 * (i - 1)) & 0x7FFF : 0, to = r.u16(var + 2 * i) & 0x7FFF;
            if (to < from || !r.has(data + from, to - from)) return v;
            d = r.sub(data + from, to - from);
        } else {
            size_t tagged = data + (count ? r.u16(var + 2 * (count - 1)) & 0x7FFF : 0);
            View g = r.sub(tagged);
            const bool big = header_.pageSize > 8192; const uint16_t mask = big ? 0x7FFF : 0x1FFF;
            size_t n = g.n >= 4 ? (g.u16(2) & mask) / 4 : 0;
            for (size_t i = 0; i < n; i++) {
                if (g.u16(4 * i) != c.id) continue;
                size_t raw = g.u16(4 * i + 2), from = raw & mask, to = i + 1 < n ? g.u16(4 * i + 6) & mask : g.n;
                if ((!big && raw & 0x2000) || to < from || !g.has(from, to - from)) return v;
                d = g.sub(from, to - from);
                if ((big || raw & 0x4000) && d.n) {
                    uint8_t f = d.u8(0); d = d.sub(1);
                    if (f & 0x18) return v;                  // several values: SRUM has none
                    if (f & 4) { v.data = longValue(t, d); v.null = v.data.empty(); return v; }
                    if (f & 2) { v.data = unpack(d); v.null = v.data.empty(); return v; }
                }
                break;
            }
            if (!d.p) return v;
        }
    }
    v.null = false;
    int size = fixedSize(c.type);
    if (size && size <= 8) {
        uint64_t x = 0;
        memcpy(&x, d.p, std::min<size_t>(d.n, size_t(size)));
        if (c.type == Long) v.num = int32_t(x); else if (c.type == Short) v.num = int16_t(x); else v.num = int64_t(x);
    } else if (d.n) v.data.assign(d.p, d.p + d.n);
    return v;
}

Bytes Database::longValue(const Table& t, View id) {
    if (!t.longPage || (id.n != 4 && id.n != 8)) return {};
    auto it = longValues_.find(t.longPage);
    if (it == longValues_.end()) {
        it = longValues_.emplace(t.longPage, std::map<Bytes, Bytes>()).first;
        std::vector<bool> seen(file_.size() / header_.pageSize);
        walk(t.longPage, page(t.longPage).u32(24), seen, [&](const Node& n) {
                it->second[n.key].assign(n.data.p, n.data.p + n.data.n);
        });
    }
    Bytes key(id.p, id.p + id.n);
    std::reverse(key.begin(), key.end());                    // the id with its use count and size; its parts follow, each with its offset
    auto part = it->second.find(key);
    if (part == it->second.end()) return {};
    size_t size = std::min<size_t>(View(part->second).u32(4), 16u << 20);
    Bytes out;
    for (++part; part != it->second.end() && part->first.size() == key.size() + 4 && std::equal(key.begin(), key.end(), part->first.begin()) && out.size() < size; ++part) {
        size_t want = 0;
        for (size_t i = key.size(); i < part->first.size(); i++) want = want << 8 | part->first[i];
        if (want != out.size()) return {};
        auto next = std::next(part);
        size_t end = size;
        if (next != it->second.end() && next->first.size() == key.size() + 4 && std::equal(key.begin(), key.end(), next->first.begin())) { end = 0; for (size_t i = key.size(); i < next->first.size(); i++) end = end << 8 | next->first[i]; }
        if (part->second.size() == end - want) out.insert(out.end(), part->second.begin(), part->second.end());
        else { Bytes u = unpack(part->second); if (u.empty()) return {}; out.insert(out.end(), u.begin(), u.end()); }
    }
    return out;
}

// shortcut: only the 7-bit methods and XPRESS; the others are not used for the short values SRUM keeps.
Bytes unpack(View v) {
    Bytes out;
    int method = v.u8(0) >> 3;
    if (method == 1 || method == 2) {                        // 7 bits for each letter
        size_t bits = v.n < 2 ? 0 : (v.n - 2) * 8 + (v.u8(0) & 7) + 1;
        for (size_t b = 0; b + 7 <= bits; b += 7) {
            out.push_back(uint8_t(v.u16(1 + b / 8) >> (b % 8) & 0x7F));
            if (v.n - 1 - b / 8 == 1) out.back() = uint8_t(v.u8(1 + b / 8) >> (b % 8) & 0x7F);
            if (method == 2) out.push_back(0);
        }
    } else if (method == 3) {                                // XPRESS: 32 flags, then letters and repeats
        size_t size = v.u16(1), at = 3, half = 0, left = 0; uint32_t flag = 0;
        while (out.size() < size) {
            if (!left) { if (!v.has(at, 4)) return {}; flag = v.u32(at); at += 4; left = 32; }
            bool repeat = flag >> --left & 1;
            if (!v.has(at, repeat ? 2 : 1)) return {};
            if (!repeat) { out.push_back(v.u8(at++)); continue; }
            size_t word = v.u16(at), back = (word >> 3) + 1, len = word & 7; at += 2;
            if (len == 7) {
                if (!half) { half = at; len = v.u8(at++) & 15; } else { len = v.u8(half) >> 4; half = 0; }
                if (len == 15) {
                    len = v.u8(at++);
                    if (len == 255) { len = v.u16(at); at += 2; if (len < 22) return {}; len -= 22; }
                    len += 15;
                }
                len += 7;
            }
            len += 3;
            if (back > out.size()) return {};
            while (len-- && out.size() < size) out.push_back(out[out.size() - back]);
        }
    }
    return out;
}

}
