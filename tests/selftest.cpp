// Checks for src/core on a small database made here, so no sample files are needed.
// g++ -std=c++17 -fsanitize=address,undefined tests/selftest.cpp src/core/*.cpp -o selftest && ./selftest
// ./selftest <SRUDB.dat> reads a real one and prints what is in it; it also tries many damaged versions of it.
#include "../src/core/srum.hpp"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>
using namespace srum;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static const size_t PAGE = 4096;
static void put(Bytes& b, uint64_t v, int n) { for (int i = 0; i < n; i++) b.push_back(uint8_t(v >> 8 * i)); }
static void set(Bytes& b, size_t at, uint64_t v, int n) { for (int i = 0; i < n; i++) b[at + i] = uint8_t(v >> 8 * i); }
static Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
static Bytes wide(const std::string& s) { Bytes b; for (char c : s) put(b, uint8_t(c), 2); put(b, 0, 2); return b; }
static void add(Bytes& b, const Bytes& x) { b.insert(b.end(), x.begin(), x.end()); }

struct Node { Bytes key, data; int flags = 0; };
static Bytes makePage(uint32_t object, uint32_t flags, const std::vector<Node>& nodes) {
    Bytes p(PAGE); size_t at = 40;
    set(p, 24, object, 4); set(p, 34, nodes.size() + 1, 2); set(p, 36, flags, 4);
    for (size_t i = 0; i <= nodes.size(); i++) {                 // node 0 is the shared key, empty here
        Bytes n;
        if (i) { put(n, nodes[i - 1].key.size(), 2); add(n, nodes[i - 1].key); add(n, nodes[i - 1].data); }
        size_t tag = PAGE - 4 * (i + 1);
        set(p, tag, n.size(), 2); set(p, tag + 2, (at - 40) | (i ? size_t(nodes[i - 1].flags) << 13 : 0), 2);
        std::copy(n.begin(), n.end(), p.begin() + at); at += n.size();
    }
    return p;
}
static Bytes number(uint32_t n) { Bytes k; for (int i = 3; i >= 0; i--) k.push_back(uint8_t(n >> 8 * i)); return k; }
static Bytes entry(uint32_t table, int kind, uint32_t id, uint32_t what, uint32_t size, const std::string& name) {      // of the catalog
    Bytes r{ 5, 128 }; put(r, 0, 2);
    put(r, table, 4); put(r, kind, 2); put(r, id, 4); put(r, what, 4); put(r, size, 4); put(r, 0, 1);
    set(r, 2, r.size(), 2); put(r, name.size(), 2); add(r, bytes(name));
    return r;
}
struct Col { const char* name; int type, size; };
static const std::vector<Col> MAP = { { "IdType", ese::UByte, 1 }, { "IdIndex", ese::Long, 4 } },
    USE = { { "AutoIncId", ese::Long, 4 }, { "TimeStamp", ese::DateTime, 8 }, { "AppId", ese::Long, 4 }, { "UserId", ese::Long, 4 }, { "FaceTime", ese::LongLong, 8 }, { "ForegroundBytesRead", ese::LongLong, 8 } };
static Bytes record(const std::vector<Col>& cols, const std::vector<uint64_t>& v, int nullAt = -1) {
    Bytes r{ uint8_t(cols.size()), 127 }; put(r, 0, 2);
    for (size_t i = 0; i < cols.size(); i++) put(r, v[i], cols[i].size);
    put(r, nullAt < 0 ? 0 : 1 << nullAt, 1);
    set(r, 2, r.size(), 2);
    return r;
}
static Bytes mapping(int type, uint32_t index, const Bytes& blob, int flags = 1) {
    Bytes r = record(MAP, { uint64_t(type), index });
    put(r, 256, 2); put(r, 4 | 0x4000, 2); put(r, flags, 1); add(r, blob);
    return r;
}
static uint64_t days(double d) { uint64_t v; memcpy(&v, &d, 8); return v; }

static Bytes database(const std::vector<std::string>& programs) {
    Bytes header(PAGE);
    set(header, 4, 0x89ABCDEF, 4); set(header, 52, 2, 4); set(header, 236, PAGE, 4);
    for (int i = 0; i < 6; i++) header[28 + i] = Bytes{ 7, 6, 5, 3, 7, 122 }[i];                    // 2022-07-03 05:06:07
    std::vector<Node> catalog, map, use, use2, longs;
    auto column = [&](uint32_t t, uint32_t id, const Col& c) { catalog.push_back({ number(uint32_t(catalog.size())), entry(t, 2, id, uint32_t(c.type), uint32_t(c.size), c.name) }); };
    auto table = [&](uint32_t t, uint32_t page, const char* n) { catalog.push_back({ number(uint32_t(catalog.size())), entry(t, 1, t, page, 0, n) }); };
    table(10, 5, "SruDbIdMapTable"); for (size_t i = 0; i < MAP.size(); i++) column(10, uint32_t(i + 1), MAP[i]);
    column(10, 256, { "IdBlob", ese::LongBinary, 0 }); catalog.push_back({ number(99), entry(10, 4, 11, 6, 0, "LV") });
    table(20, 7, "{D10CA2FE-6FCF-4F6D-848E-B2E99266FA89}"); for (size_t i = 0; i < USE.size(); i++) column(20, uint32_t(i + 1), USE[i]);
    uint32_t n = 1;
    map.push_back({ number(0), mapping(3, 1, { 1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0 }) });
    for (auto& p : programs) { n++; map.push_back({ number(n), mapping(0, n, wide(p)) }); }
    map.push_back({ number(500), mapping(0, 500, { 9, 0, 0, 0 }, 5) });                             // its text is in the long values
    Bytes text = wide("\\Device\\HarddiskVolume3\\Games\\loader.exe"), size; put(size, 1, 4); put(size, text.size(), 4);
    Bytes part0 = number(9), part1 = number(9); add(part0, number(0)); add(part1, number(40));
    longs = { { number(9), size }, { part0, Bytes(text.begin(), text.begin() + 40) }, { part1, Bytes(text.begin() + 40, text.end()) } };
    double t = 44745.0;                                                                             // 2022-07-03 00:00
    for (uint32_t i = 0; i < n + 1; i++) (i % 2 ? use2 : use).push_back({ number(i), record(USE, { i + 1, days(t + i / 24.0), i == n ? 500 : i + 1, 1, 100000000ULL * (i + 1), 2048 }, i == 1 ? 5 : -1) });
    use.push_back({ number(77), record(USE, { 77, days(t), 2, 1, 0, 0 }), 2 });                     // a deleted one
    Bytes child8, child9; put(child8, 8, 4); put(child9, 9, 4);
    Bytes out = header; add(out, header);
    for (int i = 0; i < 3; i++) out.resize(out.size() + PAGE);
    add(out, makePage(2, 3, catalog)); add(out, makePage(10, 3, map)); add(out, makePage(11, 0x83, longs));
    add(out, makePage(20, 5, { { number(1), child8 }, { number(2), child9 }, })); add(out, makePage(20, 2, use)); add(out, makePage(20, 2, use2));
    return out;
}

static void names() {
    App a = parseApp(0, "\\Device\\HarddiskVolume3\\Windows\\System32\\svchost.exe [netsvcs]");
    CHECK(a.name == "svchost.exe" && a.service == "[netsvcs]" && a.path == "\\Device\\HarddiskVolume3\\Windows\\System32\\svchost.exe" && !a.stamped);
    a = parseApp(0, "!!svchost.exe!2013/03/29:14:54:16!1f834![netsvcs] [Schedule]");
    CHECK(a.name == "svchost.exe" && a.service == "[netsvcs] [Schedule]" && a.path.empty() && a.stamped && a.checksum == 0x1f834 && a.built == 130090424560000000ULL);
    a = parseApp(2, "Microsoft.Photos_2017.39_x64__8wekyb3d8bbwe!App!RuntimeBroker.exe!2039/04/24:17:38:33!1b83b!");
    CHECK(a.type == App::StoreApp && a.name == "RuntimeBroker.exe" && a.package == "Microsoft.Photos_2017.39_x64__8wekyb3d8bbwe" && a.checksum == 0x1b83b);
    a = parseApp(2, "Microsoft.Photos_2017.39_x64__8wekyb3d8bbwe"); CHECK(a.name == "Microsoft.Photos");
    a = parseApp(0, "!!System!1970/01/01:00:00:00!0!"); CHECK(a.name == "System" && !a.stamped);
    a = parseApp(0, "\\Device\\HarddiskVolume3\\a\\hey![1].exe"); CHECK(a.name == "hey![1].exe");
    a = parseApp(0, "!!a!b.exe!2020/01/02:03:04:05!0!"); CHECK(a.name == "a!b.exe" && a.stamped);
    CHECK(parseApp(0, "").type == App::None && parseApp(1, "Dhcp").type == App::Service && parseApp(2, "svc.ownproc.s0.uc0.host1_1.0.0.0_neutral__1234567890abc").type == App::Service);
    CHECK(sidText(Bytes{ 1, 2, 0, 0, 0, 0, 0, 5, 90, 0, 0, 0, 1, 0, 0, 0 }) == "S-1-5-90-1" && sidText(Bytes{ 1, 9, 0 }).empty());
}
static void packed() {
    std::string s = "Letters in seven bits"; Bytes b{ 0 }; uint32_t hold = 0; int bits = 0;
    for (char c : s) { hold |= uint32_t(c) << bits; bits += 7; while (bits >= 8) { b.push_back(uint8_t(hold)); hold >>= 8; bits -= 8; } }
    int last = bits ? bits : 8; if (bits) b.push_back(uint8_t(hold));
    b[0] = uint8_t(1 << 3 | (last - 1)); Bytes u = ese::unpack(b); CHECK(std::string(u.begin(), u.end()) == s);
    b[0] = uint8_t(2 << 3 | (last - 1)); CHECK(utf16z(ese::unpack(b), 0) == s);
    Bytes x{ 3 << 3, 12, 0, 0, 0, 0, 0x10, 'a', 'b', 'c', 0x16, 0 };                                // abc, then 9 letters from 3 back
    u = ese::unpack(x); CHECK(std::string(u.begin(), u.end()) == "abcabcabcabc");
}
static void reading() {
    Data d; std::string e;
    CHECK(read(database({ "\\device\\harddiskvolume3\\tools\\a.exe", "\\Device\\HarddiskVolume3\\Tools\\A.exe", "!!b.exe!2020/01/02:03:04:05!abc!" }), d, e));
    CHECK(e.empty() && d.damaged == 0 && d.records.size() == 5 && d.sources.size() == 1 && d.sources[0].kind == Kind::AppUse);
    CHECK(d.header.created == 133012983670000000ULL);
    auto p = programs(d); CHECK(p.size() == 3);
    if (p.size() != 3) return;
    CHECK(d.apps[p[0].app].name == "A.exe" && p[0].count[0] == 2 && p[0].active == 500000000 && p[0].bytesRead == 2048);          // one of the two has no value
    CHECK(d.apps[p[2].app].name == "loader.exe" && p[2].last == p[2].first && p[2].last == 133012800000000000ULL + 4 * 36000000000ULL);
    CHECK(p[0].users.size() == 1 && d.users[p[0].users[0]] == "S-1-5-18" && clockJumps(d).empty());
    std::swap(d.records[0].written, d.records.back().written); CHECK(clockJumps(d).size() >= 1);
    CHECK(!read({}, d, e) && !read(Bytes(9000, 7), d, e) && !e.empty());
}
static void damage(const Bytes& good, int rounds) {              // must not crash or hang
    std::mt19937 r(1);
    for (int i = 0; i < rounds; i++) {
        Bytes b = good; Data d; std::string e;
        for (int k = 1 + int(r() % 40); k--;) b[r() % b.size()] = uint8_t(r());
        if (i % 4 == 0) for (int k = 0; k < 20; k++) { size_t page = PAGE * (r() % (b.size() / PAGE)); set(b, page + (r() % 2 ? 24 + r() % 16 : PAGE - 4 * (1 + r() % 60)), r(), 2); }
        if (i % 5 == 0) b.resize(r() % b.size());
        if (read(b, d, e)) { programs(d); clockJumps(d); }
    }
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "make") {            // make <file> <program>...: a database to try the window with
        Bytes b = database(std::vector<std::string>(argv + 3, argv + argc));
        std::ofstream(argv[2], std::ios::binary).write((const char*)b.data(), std::streamsize(b.size()));
        return 0;
    }
    if (argc > 1) {
        std::ifstream f(argv[1], std::ios::binary); Bytes b((std::istreambuf_iterator<char>(f)), {}); Data d; std::string e;
        if (!read(b, d, e)) { printf("%s\n", e.c_str()); return 1; }
        for (auto& s : d.sources) printf("%-46s %-12s %d\n", s.id.c_str(), kindName(s.kind), s.records);
        printf("%zu programs, %zu users, %d damaged pages, clock set back %zu times\n", programs(d).size(), d.users.size() - 1, d.damaged, clockJumps(d).size());
        damage(b, 60);
        return 0;
    }
    names(); packed(); reading(); damage(database({ "\\Device\\HarddiskVolume3\\a.exe", "!!b.exe!2020/01/02:03:04:05!abc!" }), 20000);
    printf(fails ? "%d checks failed\n" : "All checks passed\n", fails);
    return fails != 0;
}
