#include "srum.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace srum {

static const struct { const char* id; Kind kind; } KNOWN[] = {
    { "{D10CA2FE-6FCF-4F6D-848E-B2E99266FA89}", Kind::AppUse }, { "{973F5D5C-1D90-4944-BE8E-24B94231A174}", Kind::Network },
    { "{DD6636C4-8929-4683-974E-22C046A43763}", Kind::Connection }, { "{5C8CF1C7-7257-4F13-B223-970EF5939312}", Kind::Timeline },
    { "{7ACBBAA3-D029-4BE4-9A7A-0885927F1D8F}", Kind::Period }, { "{D10CA2FE-6FCF-4F6D-848E-B2E99266FA86}", Kind::Notification },
    { "{FEE4E14F-02A9-4550-B5CE-5FA2DA202E37}", Kind::Energy }, { "{FEE4E14F-02A9-4550-B5CE-5FA2DA202E37}LT", Kind::Energy },
    { "{DA73FB89-2BEA-4DDC-86B8-6E048C6DA477}", Kind::Energy }, { "{B6D82AF1-F780-4E17-8077-6CB9AD8A6FC4}", Kind::Energy } };
const char* kindName(Kind k) {
    static const char* n[] = { "App usage", "Network", "Connection", "Timeline", "Usage period", "Notification", "Energy", "Other" };
    return n[int(k)];
}

std::string sidText(View v) {
    size_t n = v.u8(1);
    if (v.n < 8 || n > 15 || v.n < 8 + 4 * n) return "";
    uint64_t authority = 0;
    for (int i = 2; i < 8; i++) authority = authority << 8 | v.u8(i);
    std::string s = "S-" + std::to_string(v.u8(0)) + "-" + std::to_string(authority);
    for (size_t i = 0; i < n; i++) s += "-" + std::to_string(v.u32(8 + 4 * i));
    return s;
}

static uint64_t civil(int y, int m, int d, int h, int mi, int s) {        // FILETIME
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097LL + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468 + 134774;
    return uint64_t(days * 86400 + h * 3600 + mi * 60 + s) * 10000000ULL;
}
static std::string leaf(const std::string& p) { return p.substr(p.find_last_of('\\') + 1); }

// How programs are written down:
//   \Device\HarddiskVolume3\Windows\System32\svchost.exe [netsvcs]
//   !!svchost.exe!2013/03/29:14:54:16!1f834![netsvcs] [Schedule]
//   Package_1.0.0.0_x64__publisher!App!program.exe!2017/12/08:20:01:04!1b83b!
App parseApp(int type, const std::string& text) {
    App a; a.recorded = text;
    a.type = text.empty() ? App::None : type == 1 ? App::Service : type == 2 ? App::StoreApp : App::Program;
    if (a.type == App::None) return a;
    std::string t = text;
    for (size_t p = t.find('!'); p != std::string::npos; p = t.find('!', p + 1)) {
        int y, mo, d, h, mi, s, n = 0; unsigned sum = 0;
        if (sscanf(t.c_str() + p, "!%4d/%2d/%2d:%2d:%2d:%2d!%x!%n", &y, &mo, &d, &h, &mi, &s, &sum, &n) != 7 || !n || y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31) continue;
        a.stamped = sum || y != 1970 || mo != 1 || d != 1;                   // parts of Windows without a file have neither
        if (a.stamped) { a.checksum = sum; a.built = civil(y, mo, d, h, mi, s); }
        a.service = t.substr(p + size_t(n));
        t.resize(p);
        break;
    }
    if (a.type == App::Program) {
        if (t.compare(0, 2, "!!") == 0) a.name = t.substr(2);
        else if (t[0] == '\\') {
            size_t s = t.find(" [", t.find_last_of('\\'));                 // a file name can have brackets too: svchost.exe [group]
            if (s != std::string::npos && t.back() == ']' && s >= 4 && lower(t.substr(s - 4, 4)) == ".exe") { a.service = t.substr(s + 1); t.resize(s); }
            a.path = t; a.name = leaf(t);
        } else a.name = t;
    } else if (a.type == App::StoreApp) {
        size_t s = t.find('!');
        a.package = t.substr(0, s);
        if (a.package.compare(0, 4, "svc.") == 0) a.type = App::Service;         // a service in its own container
        a.name = t.size() < text.size() ? t.substr(t.find_last_of('!') + 1) : a.package.substr(0, a.package.find('_'));
    } else a.name = t;
    if (a.name.empty()) a.name = text;
    return a;
}

static uint64_t fromDays(int64_t bits) {                                    // days since 1899-12-30 as a double
    double d; memcpy(&d, &bits, 8);
    if (!(d > 1 && d < 100000)) return 0;
    return uint64_t(std::llround((d + 109205) * 86400)) * 10000000ULL;
}

int64_t Data::get(const Record& r, const char* field) const {
    auto& f = sources[size_t(r.source)].fields;
    for (size_t i = 0; i < f.size(); i++) if (f[i].name == field) return pool[r.values + i];
    return NOTHING;
}

bool read(Bytes file, Data& out, std::string& error) {
    out = Data();
    ese::Database db;
    if (!db.open(std::move(file), error)) return false;
    out.header = db.header();
    out.apps.emplace_back(); out.users.emplace_back();
    std::map<int64_t, int> appAt, userAt;                                    // the numbers in the records
    std::map<std::string, int> paths;                                        // the network table writes paths in lower case: the same program
    bool map = false;
    for (auto& t : db.tables()) {
        auto *type = t.column("IdType"), *id = t.column("IdIndex"), *blob = t.column("IdBlob");
        if (t.name != "SruDbIdMapTable" || !type || !id || !blob) continue;
        map = true;
        db.records(t, [&](View r) {
            auto kind = db.value(t, *type, r), n = db.value(t, *id, r), b = db.value(t, *blob, r);
            if (n.null || b.data.empty()) return;
            if (kind.num == 3) { userAt[n.num] = int(out.users.size()); out.users.push_back(sidText(b.data)); }
            else {
                App a = parseApp(int(kind.num), utf16z(b.data, 0));
                int at = int(out.apps.size());
                if (a.type == App::Program && !a.stamped) at = paths.emplace(lower((a.path.empty() ? a.name : a.path) + "\n" + a.service), at).first->second;
                appAt[n.num] = at;
                if (at == int(out.apps.size())) out.apps.push_back(std::move(a));
                else if (!a.path.empty() && lower(out.apps[size_t(at)].path) == out.apps[size_t(at)].path) out.apps[size_t(at)] = std::move(a);
            }
        });
    }
    if (!map) { error = "This database is not from SRUM"; return false; }

    for (auto& t : db.tables()) {
        auto *id = t.column("AutoIncId"), *when = t.column("TimeStamp"), *app = t.column("AppId"), *user = t.column("UserId");
        if (t.name[0] != '{' || !id || !when || !app || !user) continue;
        Source s; s.id = t.name;
        for (auto& k : KNOWN) if (s.id == k.id) s.kind = k.kind;
        std::vector<const ese::Column*> columns;
        for (auto& c : t.columns) if (&c != id && &c != when && &c != app && &c != user) { columns.push_back(&c); s.fields.push_back({ c.name, c.type }); }
        const int source = int(out.sources.size()), end = int(std::find_if(s.fields.begin(), s.fields.end(), [](const Field& f) { return f.name == "EndTime"; }) - s.fields.begin());
        db.records(t, [&](View v) {
            Record r; r.source = source; r.id = int(db.value(t, *id, v).num);
            r.time = r.written = fromDays(db.value(t, *when, v).num);
            auto at = [](std::map<int64_t, int>& m, const ese::Value& n) { auto i = m.find(n.num); return n.null || i == m.end() ? 0 : i->second; };
            auto a = db.value(t, *app, v);
            r.app = at(appAt, a); r.user = at(userAt, db.value(t, *user, v));
            r.values = uint32_t(out.pool.size());
            for (auto* c : columns) {
                auto x = db.value(t, *c, v);
                if (x.null) out.pool.push_back(NOTHING);
                else if (x.data.empty()) out.pool.push_back(x.num);
                else {
                    std::string text;
                    if (c->type == ese::Text || c->type == ese::LongText) text = utf16z(x.data, 0);
                    else for (uint8_t b : x.data) text += hex(b, 2) + " ";
                    out.pool.push_back(int64_t(out.texts.size())); out.texts.push_back(text);
                }
            }
            if (size_t(end) < columns.size()) {                             // these tables know the time better than "the last hour"
                int64_t e = out.pool[r.values + size_t(end)];
                if (e != NOTHING && saneTime(uint64_t(e))) r.time = uint64_t(e);
            }
            s.records++;
            out.records.push_back(r);
        });
        out.sources.push_back(std::move(s));
    }
    out.damaged = db.damagedPages();
    return true;
}

std::vector<Program> programs(const Data& d) {
    std::vector<Program> all(d.apps.size()), out;
    for (auto& r : d.records) {
        Kind k = d.sources[size_t(r.source)].kind;
        if (!r.app || k == Kind::Energy) continue;                           // energy also counts the screen and other parts of the PC
        Program& p = all[size_t(r.app)];
        p.app = r.app; p.count[int(k)]++;
        if (r.time) { p.first = p.first ? std::min(p.first, r.time) : r.time; p.last = std::max(p.last, r.time); }
        if (r.user && !isLogonSid(d.users[size_t(r.user)]) && std::find(p.users.begin(), p.users.end(), r.user) == p.users.end()) p.users.push_back(r.user);
        auto add = [&](uint64_t& to, const char* f) { int64_t v = d.get(r, f); if (v > 0) to += uint64_t(v); };
        if (k == Kind::Network) { add(p.sent, "BytesSent"); add(p.received, "BytesRecvd"); }
        if (k == Kind::Timeline) { add(p.focus, "InFocusS"); add(p.input, "UserInputS"); }
        if (k == Kind::AppUse) {
            add(p.active, "FaceTime"); add(p.cycles, "ForegroundCycleTime"); add(p.cycles, "BackgroundCycleTime");
            add(p.bytesRead, "ForegroundBytesRead"); add(p.bytesRead, "BackgroundBytesRead");
            add(p.bytesWritten, "ForegroundBytesWritten"); add(p.bytesWritten, "BackgroundBytesWritten");
        }
    }
    for (auto& p : all) if (p.app) out.push_back(std::move(p));
    return out;
}

std::vector<ClockJump> clockJumps(const Data& d) {
    std::vector<ClockJump> out;
    for (size_t s = 0; s < d.sources.size(); s++) {                          // the app usage table: it gets records every hour
        if (d.sources[s].kind != Kind::AppUse) continue;
        std::vector<const Record*> list;
        for (auto& r : d.records) if (r.source == int(s) && r.written) list.push_back(&r);
        std::sort(list.begin(), list.end(), [](const Record* a, const Record* b) { return a->id < b->id; });
        for (size_t i = 1; i < list.size(); i++)
            if (list[i]->written + 6000000000ULL < list[i - 1]->written) out.push_back({ list[i - 1]->written, list[i]->written });     // more than 10 minutes
    }
    return out;
}

}
