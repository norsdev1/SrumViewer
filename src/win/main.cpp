// SrumViewer v1.0.0 - made by Nors
// Shows what Windows recorded in its SRUM database: which programs ran, when, and how much they sent and received.

#include "common.h"
#include "checks.h"

// ============================================================ data
struct AppInfo {                                               // one for each entry of g_data.apps
    std::wstring name, path, hay;                              // hay: lower case text the search looks in
    std::wstring signature, signer;
    State state = State::None; bool matched = false;           // matched: the path was found by comparing the file, it is not in the database
    FileCheck file;
};
static HWND g_hwnd;
#define WM_APP_LOADED (WM_APP + 1)
#define WM_APP_FILEINFO (WM_APP + 2)

static std::recursive_mutex g_m;    // guards the data and messages: the window holds it while it handles a message
static srum::Data g_data;
static std::vector<AppInfo> g_apps;
static std::vector<srum::Program> g_programs;
static std::vector<std::wstring> g_users;                      // names, in the order of g_data.users
static std::map<int64_t, std::wstring> g_networks;             // Wi-Fi names
static std::wstring g_warning, g_error;
static RecordFacts g_facts;         // of the whole database, for the bypass checks
static std::atomic<bool> g_loading{ false }, g_cancel{ false };
static std::atomic<int> g_done{ 0 }, g_total{ 0 };
static std::thread g_worker;
static bool g_live = true;          // reading this PC, not copied files
static std::wstring g_source;       // file or folder that was opened, empty for this PC

enum { PROGRAMS, RECORDS };
static int g_mode = PROGRAMS;       // what the rows are: g_programs or g_data.records
static int g_only = 0;              // records of one program only, 0 for all
static int g_sel = -1;              // row index
static std::vector<int> g_view;     // filtered + sorted rows
static bool g_dirty = true;         // g_view has to be made again
static std::atomic<bool> g_stale{ false };   // a file check changed something the filters look at
static std::wstring g_search;
enum { F_NOTONDISK, F_ONDISK, F_LOGON, F_NETWORK, F_COUNT };
static ULONGLONG g_logon = 0;       // last interactive logon (UTC filetime)
static bool g_fOn[F_COUNT];         // filter pills; several on = a row must match all of them
enum { T_APPUSE, T_NETWORK, T_CONNECTION, T_TIMELINE, T_OTHER, T_COUNT };
static bool g_tOn[T_COUNT];         // type pills of the records; several on = one of them
static int g_fCount[F_COUNT], g_tCount[T_COUNT];
enum { COL_TIME, COL_NAME, COL_USER, COL_STATUS, COL_SIG, COL_SENT, COL_RECEIVED, COL_ACTIVE, COL_TYPE, COL_WHAT, COL_PATH };
static const int MAX_COLS = 9;
static const std::vector<int> COLS[2] = { { COL_TIME, COL_NAME, COL_USER, COL_STATUS, COL_SIG, COL_SENT, COL_RECEIVED, COL_ACTIVE, COL_PATH }, { COL_TIME, COL_TYPE, COL_NAME, COL_USER, COL_SENT, COL_RECEIVED, COL_WHAT, COL_PATH } };
static const wchar_t* COL_NAMES[] = { L"Last Seen", L"Name", L"User", L"Status", L"Signature", L"Sent", L"Received", L"Active Time", L"Type", L"Recorded", L"Path" };
static float g_colW[2][MAX_COLS] = { { 142, 240, 110, 92, 86, 80, 80, 112, 0 }, { 142, 98, 200, 100, 80, 80, 330, 0 } };   // at 100% scale; Path gets what is left over
static int g_sortCol[2] = { COL_TIME, COL_TIME }; static bool g_sortAsc[2] = { false, false };
static float g_split = 0.62f;       // list/details height
static bool g_details = false;      // details panel, opened from the right-click menu
static bool g_reveal = false;       // scroll the selected row into view on the next paint
static RECT g_splitRectY{};         // splitter area, for the resize cursor
static RECT g_colEdge[MAX_COLS]{};  // header edges to drag, for the resize cursor
static int g_version = 0;            // changes when other data was loaded or entries were put together
static std::vector<std::pair<RECT, int>> g_rowHits;    // rows of the last paint, for right-click
static bool g_menuOpen = false;
static std::wstring g_flash; static DWORD g_flashTick = 0;

// last interactive logon of a real user; boot time if none is found
static ULONGLONG LastLogon() {
    FILETIME now; GetSystemTimeAsFileTime(&now);
    ULONGLONG boot = FtToU(now) - GetTickCount64() * 10000ULL, best = 0;
    ULONG n = 0; PLUID ls = nullptr;
    if (LsaEnumerateLogonSessions(&n, &ls) != 0) return boot;
    for (ULONG i = 0; i < n; i++) {
        PSECURITY_LOGON_SESSION_DATA d = nullptr;
        if (LsaGetLogonSessionData(&ls[i], &d) != 0 || !d) continue;
        std::wstring dom(d->LogonDomain.Buffer ? d->LogonDomain.Buffer : L"", d->LogonDomain.Length / 2);
        bool human = d->LogonType == Interactive || d->LogonType == RemoteInteractive || d->LogonType == CachedInteractive;
        if (human && dom != L"Window Manager" && dom != L"Font Driver Host") best = std::max(best, (ULONGLONG)d->LogonTime.QuadPart);
        LsaFreeReturnBuffer(d);
    }
    LsaFreeReturnBuffer(ls);
    return best ? best : boot;
}

static void Flash(const std::wstring& s) { g_flash = s; g_flashTick = GetTickCount(); }
static void CopyText(const std::wstring& s) {
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * 2);
    if (h) { memcpy(GlobalLock(h), s.c_str(), (s.size() + 1) * 2); GlobalUnlock(h); SetClipboardData(CF_UNICODETEXT, h); }
    CloseClipboard();
    Flash(L"Copied to clipboard");
}
static void OpenInExplorer(const std::wstring& path) {
    std::wstring p = path;
    if (p.empty()) return;
    if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring args = L"/select,\"" + p + L"\"";
        ShellExecuteW(g_hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        std::wstring d = DirOf(p);
        auto isDir = [](const std::wstring& x) { DWORD a = GetFileAttributesW(x.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); };
        while (!d.empty() && !isDir(d)) d = DirOf(d);   // only ever open a folder, never a file
        if (d.empty()) { Flash(L"Folder does not exist"); return; }
        ShellExecuteW(g_hwnd, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        Flash(L"File is gone, opened the nearest existing folder");
    }
}

struct KV { std::wstring k, v; Col c; };

static int AppOf(int row) { return g_mode == PROGRAMS ? g_programs[row].app : g_data.records[row].app; }
static ULONGLONG TimeOf(int row) { return g_mode == PROGRAMS ? g_programs[row].last : g_data.records[row].time; }
static size_t RowCount() { return g_mode == PROGRAMS ? g_programs.size() : g_data.records.size(); }

static std::wstring FmtBytes(uint64_t n) {
    if (n < 1024) return Fmt(L"%llu B", (unsigned long long)n);
    double v = (double)n; int u = -1;
    while (v >= 1024 && u < 3) { v /= 1024; u++; }
    return Fmt(v < 10 ? L"%.1f %ls" : L"%.0f %ls", v, u == 0 ? L"KB" : u == 1 ? L"MB" : u == 2 ? L"GB" : L"TB");
}
static std::wstring FmtSpan(uint64_t seconds) {
    if (seconds < 60) return Fmt(L"%llus", (unsigned long long)seconds);
    if (seconds < 3600) return Fmt(L"%llum %02llus", (unsigned long long)seconds / 60, (unsigned long long)seconds % 60);
    return Fmt(L"%lluh %02llum", (unsigned long long)seconds / 3600, (unsigned long long)seconds / 60 % 60);
}
static AppInfo MakeApp(const srum::App& a, const std::map<std::wstring, std::wstring>& drives) {
    AppInfo i;
    i.name = widen(a.name) + (a.service.empty() ? L"" : L" " + widen(a.service));
    i.path = g_live ? drivePath(drives, widen(a.path)) : widen(a.path);
    bool look = g_live && a.type != srum::App::Service && (!i.path.empty() || a.stamped);
    i.state = look ? State::Checking : State::None;
    i.hay = Lower(i.name + L"\n" + i.path + L"\n" + widen(a.recorded));
    return i;
}
// Calls job(i) for 0 to n - 1 on several threads.
template <class F> static void Parallel(size_t n, F&& job) {
    std::atomic<size_t> next{ 0 };
    std::vector<std::thread> pool;
    for (unsigned t = 0, k = std::max(2u, std::min(6u, std::thread::hardware_concurrency())); t < k; t++)
        pool.emplace_back([&] { for (size_t i; !g_cancel && (i = next++) < n;) job(i); });
    for (auto& t : pool) t.join();
}
static void SetFile(size_t app, const FileCheck& c, bool matched) {
    std::lock_guard<std::recursive_mutex> l(g_m);
    AppInfo& i = g_apps[app];
    i.state = c.state; i.file = c; i.signature = widen(c.signature); i.signer = widen(c.signer); i.matched = matched;
    if (!c.path.empty()) i.path = c.path;
    i.hay += Lower(L"\n" + i.path + L"\n" + i.signer);
    g_stale = true;
    if (++g_done == g_total) PostMessageW(g_hwnd, WM_APP_FILEINFO, 0, 0);       // until then the timer redraws
}
static RecordFacts Facts(const Loaded& d) {
    RecordFacts f;
    f.error = d.error; f.read = d.error.empty(); f.logs = d.logs; f.damaged = d.data.damaged; f.records = d.data.records.size();
    f.made = d.data.header.created;
    for (auto& r : d.data.records) {     // energy and notification records can be months older, they would hide that the rest is gone
        srum::Kind k = d.data.sources[r.source].kind;
        if (!r.written) continue;
        f.first = f.first ? std::min<ULONGLONG>(f.first, r.written) : r.written;
        if (k != srum::Kind::AppUse && k != srum::Kind::Network) continue;
        f.oldest = f.oldest ? std::min<ULONGLONG>(f.oldest, r.written) : r.written; f.newest = std::max<ULONGLONG>(f.newest, r.written);
    }
    for (auto& s : d.data.sources) { if (s.kind == srum::Kind::AppUse) f.appUse += s.records; if (s.kind == srum::Kind::Network) f.network += s.records; }
    f.jumps = srum::clockJumps(d.data);
    return f;
}
static void LoadAndCheck() {
    Loaded d; RecordFacts facts; std::vector<AppInfo> apps; std::vector<srum::Program> list;
    try {
        d = g_live ? loadPC() : loadPath(g_source);
        facts = Facts(d);
        auto& all = d.data.records;                                // only the last day is shown; a copied file ends at its newest record
        const ULONGLONG from = (g_live ? Now() : facts.newest) - std::min(g_live ? Now() : facts.newest, DAY);
        all.erase(std::remove_if(all.begin(), all.end(), [&](const srum::Record& x) { return x.time < from; }), all.end());
        const auto drives = driveNumbers();
        for (auto& a : d.data.apps) apps.push_back(MakeApp(a, drives));
        list = srum::programs(d.data);
        for (auto& p : list) for (int u : p.users) apps[p.app].hay += L"\n" + Lower(d.users[u]);
    } catch (...) { d = Loaded(); d.error = L"The SRUM database could not be read"; facts = Facts(d); apps.clear(); list.clear(); }
    std::vector<size_t> paths, names, older;                       // programs with a path, those with only a name, and those with a path but no record in the last day
    std::vector<char> shown(apps.size());
    for (auto& x : d.data.records) shown[x.app] = 1;
    std::vector<srum::App> known = d.data.apps; std::vector<std::wstring> where;
    for (size_t i = 0; i < apps.size(); i++) {
        if (apps[i].state == State::Checking && (shown[i] || !apps[i].path.empty())) (apps[i].path.empty() ? names : shown[i] ? paths : older).push_back(i);
        where.push_back(apps[i].path);
    }
    {
        std::lock_guard<std::recursive_mutex> l(g_m);
        g_data = std::move(d.data); g_apps = std::move(apps); g_programs = std::move(list); g_users = std::move(d.users); g_networks = std::move(d.networks);
        g_facts = std::move(facts);
        g_error = d.error; g_warning.clear();
        for (auto& n : d.notes) g_warning += (g_warning.empty() ? L"" : L"   |   ") + n;
        g_done = 0; g_total = (int)(paths.size() + names.size());
        g_sel = -1; g_only = 0; g_view.clear(); g_dirty = true; g_version++;
        g_loading = false;
    }
    PostMessageW(g_hwnd, WM_APP_LOADED, 0, 0);

    std::mutex m; std::multimap<std::wstring, FileCheck> found;    // by file name
    Parallel(paths.size(), [&](size_t i) {
        FileCheck c;
        try { c = checkFile(where[paths[i]]); } catch (...) { c = FileCheck(); }
        if (c.program) { std::lock_guard<std::mutex> l(m); found.emplace(Lower(c.path.substr(c.path.find_last_of(L'\\') + 1)), c); }
        SetFile(paths[i], c, false);
    });
    Parallel(older.size(), [&](size_t i) {                         // only to find the files of the rest
        FileCheck c; c.path = where[older[i]];
        if (c.path.size() > 3 && c.path[1] == L':' && readStamp(c.path, c)) { std::lock_guard<std::mutex> l(m); found.emplace(Lower(c.path.substr(c.path.find_last_of(L'\\') + 1)), c); }
    });
    // The rest is recorded with its build time and checksum. If a file with that name has the same ones, it is that file.
    wchar_t win[MAX_PATH] = L"C:\\Windows"; GetWindowsDirectoryW(win, MAX_PATH);
    Parallel(names.size(), [&](size_t i) {
        const srum::App& a = known[names[i]]; FileCheck c; std::wstring n = widen(a.name);
        try {
            auto r = found.equal_range(Lower(n));
            for (auto f = r.first; f != r.second && c.path.empty(); ++f) if (sameBuild(a, f->second)) c = f->second;
            if (!c.path.empty() && c.state == State::None) c = checkFile(c.path);
            if (c.path.empty() && n.find_first_of(L"\\/:") == std::wstring::npos)
                for (const wchar_t* sub : { L"\\System32\\", L"\\SysWOW64\\", L"\\" }) {
                    FileCheck s; std::wstring p = win + std::wstring(sub) + n;
                    if (readStamp(p, s) && sameBuild(a, s)) { c = checkFile(p); break; }
                }
        } catch (...) { c = FileCheck(); }
        SetFile(names[i], c, !c.path.empty());
    });
    if (g_cancel) return;
    std::lock_guard<std::recursive_mutex> l(g_m);                  // found: now it is one program with the entry that has the path
    std::map<std::wstring, int> byPath; std::vector<int> to(g_apps.size());
    auto key = [](size_t i) { return Lower(g_apps[i].path) + L"\n" + widen(g_data.apps[i].service); };
    for (size_t i : paths) byPath.emplace(key(i), (int)i);
    bool any = false;
    for (size_t i = 0; i < to.size(); i++) to[i] = (int)i;
    for (size_t i : names) {
        auto p = byPath.end();
        if (g_apps[i].matched) p = byPath.find(key(i));
        if (p == byPath.end()) continue;
        srum::App &a = g_data.apps[p->second], &b = g_data.apps[i];
        a.stamped = true; a.built = b.built; a.checksum = b.checksum; to[i] = p->second; any = true;
    }
    if (!any) return;
    const int selected = g_mode == PROGRAMS && g_sel >= 0 ? to[AppOf(g_sel)] : 0;
    for (auto& r : g_data.records) r.app = to[r.app];
    g_only = to[g_only];
    g_programs = srum::programs(g_data);
    if (g_mode == PROGRAMS) {
        g_sel = -1; g_view.clear();
        for (size_t i = 0; i < g_programs.size(); i++) if (g_programs[i].app == selected) g_sel = (int)i;
        g_rowHits.clear(); g_menuOpen = false;
    }
    g_dirty = true; g_version++;
    PostMessageW(g_hwnd, WM_APP_FILEINFO, 0, 0);
}
static void StartLoad() {
    if (g_loading) return;
    g_loading = true;
    g_logon = LastLogon();
    g_cancel = true;                          // stop the checks of the old list first
    std::thread old = std::move(g_worker);
    g_worker = std::thread([](std::thread prev) {
        if (prev.joinable()) prev.join();
        g_cancel = false;
        LoadAndCheck();
    }, std::move(old));
}


// ---------- derived data
static const wchar_t* StatusText(int app) {
    static const wchar_t* n[] = { L"-", L"...", L"On disk", L"Not on disk", L"No drive", L"Network" };
    const AppInfo& i = g_apps[app]; auto type = g_data.apps[app].type;
    if (i.state != State::None) return n[(int)i.state];
    if (type == srum::App::Service) return L"Service";
    if (type == srum::App::StoreApp) return L"Store app";
    return g_live && g_data.apps[app].stamped ? L"Name only" : L"-";
}
static bool IsFile(const AppInfo& r) { return r.state == State::OnDisk || r.state == State::NotOnDisk; }
static bool Gone(const AppInfo& r) { return r.state == State::NotOnDisk || r.state == State::NoDrive; }
static bool OnDisk(const AppInfo& r) { return r.state == State::OnDisk; }
static Col StatusColor(const AppInfo& r) { return Gone(r) ? C_RED : OnDisk(r) ? C_GREEN : C_DIM; }
static bool Unsigned(const AppInfo& r) { return r.signature == L"Unsigned" || r.signature == L"Invalid"; }
static Col SigColor(const AppInfo& r) { return r.signature == L"Signed" ? C_GREEN : Unsigned(r) ? C_RED : C_DIM; }

static std::wstring CardName(int64_t luid) {
    int type = int(uint64_t(luid) >> 48);
    switch (type) { case 6: return L"Ethernet"; case 71: return L"Wi-Fi"; case 23: return L"PPP / VPN"; case 53: return L"Virtual / VPN"; case 131: return L"Tunnel"; case 24: return L"Loopback"; case 243: case 244: return L"Mobile data"; }
    return Fmt(L"Network type %d", type);
}
static std::wstring NetworkName(const srum::Record& r) {
    int64_t luid = g_data.get(r, "InterfaceLuid"), id = g_data.get(r, "L2ProfileId");
    std::wstring s = luid == srum::NOTHING ? L"" : CardName(luid);
    if (id == srum::NOTHING || !id) return s;
    auto n = g_networks.find(id);
    return s + (n == g_networks.end() ? Fmt(L" (network %lld)", (long long)id) : L" \"" + n->second + L"\"");
}
static int TypeOf(const srum::Record& r) { return std::min(int(g_data.sources[r.source].kind), int(T_OTHER)); }
static std::wstring What(const srum::Record& r) {      // the record in a few words
    auto get = [&](const char* f) -> uint64_t { int64_t v = g_data.get(r, f); return v > 0 ? uint64_t(v) : 0; };
    std::wstring s;
    auto add = [&](const std::wstring& t) { s += (s.empty() ? L"" : L", ") + t; };
    auto clock = [](uint64_t t) { return FmtTime(t).substr(11); };
    switch (g_data.sources[r.source].kind) {
        case srum::Kind::AppUse:
            add(L"Active " + FmtSpan(get("FaceTime") / 10000000));
            if (uint64_t n = get("ForegroundBytesRead") + get("BackgroundBytesRead")) add(L"read " + FmtBytes(n));
            if (uint64_t n = get("ForegroundBytesWritten") + get("BackgroundBytesWritten")) add(L"written " + FmtBytes(n));
            break;
        case srum::Kind::Network: add(L"Sent " + FmtBytes(get("BytesSent"))); add(L"received " + FmtBytes(get("BytesRecvd"))); add(NetworkName(r)); break;
        case srum::Kind::Connection: add(NetworkName(r)); add(L"connected " + FmtSpan(get("ConnectedTime"))); break;
        case srum::Kind::Timeline:
            if (srum::saneTime(get("EndTime"))) add(L"Ran " + clock(r.time - get("SpanMS") * 10000) + L" - " + clock(r.time));
            if (uint64_t n = get("InFocusS")) add(L"in focus " + FmtSpan(n));
            if (uint64_t n = get("KeyboardInputS")) add(L"keyboard " + FmtSpan(n));
            if (uint64_t n = get("MouseInputS")) add(L"mouse " + FmtSpan(n));
            break;
        case srum::Kind::Period: if (srum::saneTime(get("StartTime")) && srum::saneTime(get("EndTime"))) add(L"From " + FmtTime(get("StartTime")) + L" to " + clock(get("EndTime"))); break;
        case srum::Kind::Notification: add(L"Push notification, " + FmtBytes(get("PayloadSize"))); break;
        default: break;
    }
    return s.empty() ? L"-" : s;
}
static std::wstring UserNames(int row) {
    if (g_mode == RECORDS) { int u = g_data.records[row].user; return u ? g_users[u] : L"-"; }
    std::vector<std::wstring> names;
    for (int u : g_programs[row].users) if (std::find(names.begin(), names.end(), g_users[u]) == names.end()) names.push_back(g_users[u]);
    std::wstring s;
    for (auto& n : names) s += (s.empty() ? L"" : L", ") + n;
    return s.empty() ? L"-" : s;
}
static uint64_t Number(int row, int col) {             // for the columns that sort by a number
    if (col == COL_TIME) return TimeOf(row);
    if (g_mode == RECORDS) { int64_t n = g_data.get(g_data.records[row], col == COL_SENT ? "BytesSent" : "BytesRecvd"); return n > 0 ? uint64_t(n) : 0; }
    const srum::Program& p = g_programs[row];
    return col == COL_SENT ? p.sent : col == COL_RECEIVED ? p.received : p.active;
}
static bool IsNumber(int col) { return col == COL_TIME || col == COL_SENT || col == COL_RECEIVED || col == COL_ACTIVE; }
static std::wstring CellText(int row, int col) {
    int a = AppOf(row); const AppInfo& i = g_apps[a];
    switch (col) {
        case COL_TIME: return FmtTime(TimeOf(row));
        case COL_NAME: return a ? i.name : L"-";
        case COL_USER: return UserNames(row);
        case COL_STATUS: return StatusText(a);
        case COL_SIG: return i.state == State::Checking ? L"..." : i.signature.empty() ? L"-" : i.signature;
        case COL_SENT: case COL_RECEIVED: { uint64_t n = Number(row, col); return n ? FmtBytes(n) : L"-"; }
        case COL_ACTIVE: { uint64_t n = Number(row, col) / 10000000; return n ? FmtSpan(n) : L"-"; }
        case COL_TYPE: return widen(srum::kindName(g_data.sources[g_data.records[row].source].kind));
        case COL_WHAT: { const srum::Record& r = g_data.records[row]; return TypeOf(r) == T_NETWORK ? NetworkName(r) : What(r); }      // sent and received have their own columns
        case COL_PATH: return i.path;
    }
    return L"";
}
static bool PassFilter(int row, int f) {
    const AppInfo& i = g_apps[AppOf(row)];
    switch (f) {
        case F_NOTONDISK: return Gone(i);
        case F_ONDISK: return OnDisk(i);
        case F_LOGON: return g_live && TimeOf(row) >= g_logon;
        case F_NETWORK: return g_mode == PROGRAMS && (g_programs[row].sent || g_programs[row].received);
    }
    return false;
}
static void BuildView() {
    static std::wstring lastSearch; static DWORD lastBuild = 0;
    if (g_search != lastSearch) { lastSearch = g_search; g_dirty = true; }
    if (g_stale && (g_done == g_total || GetTickCount() - lastBuild > 700)) g_dirty = true;       // not for every single file
    if (!g_dirty) return;
    g_dirty = false; g_stale = false; lastBuild = GetTickCount();
    g_view.clear();
    std::fill(g_fCount, g_fCount + F_COUNT, 0); std::fill(g_tCount, g_tCount + T_COUNT, 0);
    std::wstring q = Lower(g_search);
    std::vector<char> hit(g_apps.size());
    for (size_t i = 0; i < g_apps.size(); i++) hit[i] = q.empty() || g_apps[i].hay.find(q) != std::wstring::npos;
    std::vector<std::wstring> users;
    if (g_mode == RECORDS && !q.empty()) for (auto& u : g_users) users.push_back(Lower(u));
    bool types = false;
    for (bool t : g_tOn) types = types || t;
    for (int i = 0; i < (int)RowCount(); i++) {
        int a = AppOf(i);
        if (g_mode == RECORDS && g_only && a != g_only) continue;
        bool pass = hit[a];
        if (g_mode == RECORDS) {
            const srum::Record& r = g_data.records[i]; int t = TypeOf(r);
            if (!pass) pass = users[r.user].find(q) != std::wstring::npos || (t == T_NETWORK || t == T_CONNECTION ? Lower(NetworkName(r)).find(q) != std::wstring::npos : false);
            if (!pass) continue;                             // here the filters count what the search found
            g_tCount[t]++;
            pass = types ? g_tOn[t] : g_data.sources[r.source].kind != srum::Kind::Energy;
        }
        for (int f = 0; f < F_COUNT; f++) { bool p = PassFilter(i, f); g_fCount[f] += p; pass = pass && (p || !g_fOn[f]); }
        if (pass) g_view.push_back(i);
    }
    const int col = g_sortCol[g_mode]; const bool asc = g_sortAsc[g_mode];
    std::vector<std::wstring> keys(IsNumber(col) ? 0 : RowCount());
    std::vector<uint64_t> numbers(IsNumber(col) ? RowCount() : 0);
    if (IsNumber(col)) for (int i : g_view) numbers[i] = Number(i, col);
    if (!IsNumber(col)) for (int i : g_view) keys[i] = Lower(CellText(i, col));
    std::stable_sort(g_view.begin(), g_view.end(), [&](int a, int b) {
        if (IsNumber(col)) { uint64_t x = numbers[a], y = numbers[b]; return x == y ? TimeOf(a) > TimeOf(b) : asc ? x < y : x > y; }
        int c = keys[a].compare(keys[b]);
        return c == 0 ? TimeOf(a) > TimeOf(b) : asc ? c < 0 : c > 0;
    });
}
static std::wstring FieldLabel(std::string n) {         // "ForegroundBytesRead" to "Foreground bytes read"
    if (n == "FaceTime") return L"Active time";
    if (n == "InterfaceLuid") return L"Network card";
    if (n == "L2ProfileId") return L"Wi-Fi network";
    if (n == "BytesRecvd") return L"Bytes received";
    size_t z = n.size();
    if (z > 2 && n.compare(z - 2, 2, "MS") == 0) n.resize(z - 2); else if (z > 1 && n[z - 1] == 'S') n.resize(z - 1);      // the unit is shown with the value
    std::wstring out; auto up = [&](size_t i) { return i < n.size() && isupper((unsigned char)n[i]); };
    for (size_t i = 0; i < n.size(); i++) {
        bool start = i && up(i) && (!up(i - 1) || (i + 1 < n.size() && islower((unsigned char)n[i + 1])));
        if (start) out += L' ';
        bool word = i && up(i) && !up(i + 1) && (start || !up(i - 1));
        out += wchar_t(word && i + 1 < n.size() ? tolower(n[i]) : n[i]);
    }
    return out;
}
static std::wstring FieldText(const srum::Record& r, const srum::Field& f, int64_t v) {
    const std::string& n = f.name; auto has = [&](const char* t) { return n.find(t) != std::string::npos; };
    if (f.type == ese::Text || f.type == ese::LongText || f.type == ese::Binary || f.type == ese::LongBinary || f.type == ese::GuidType) return widen(g_data.texts[size_t(v)]);
    if (n == "EndTime" || n == "StartTime" || n == "ConnectStartTime" || n == "EventTimestamp") return v > 0 && srum::saneTime(uint64_t(v)) ? FmtTime(uint64_t(v)) : L"-";
    if (n == "FaceTime") return FmtSpan(uint64_t(v) / 10000000);
    if (n == "InterfaceLuid") return CardName(v) + Fmt(L"  (0x%llX)", (unsigned long long)v);
    if (n == "L2ProfileId") return v ? NetworkName(r) + Fmt(L"  (%lld)", (long long)v) : L"None";
    if (n == "ConnectedTime" || (n.size() > 1 && n.back() == 'S' && n[n.size() - 2] != 'M')) return FmtSpan(uint64_t(v));
    if (n.size() > 2 && n.compare(n.size() - 2, 2, "MS") == 0) return Fmt(L"%.3f s", double(v) / 1000);
    if (has("Bytes") || n == "PayloadSize") return FmtBytes(uint64_t(v)) + (v >= 1024 ? Fmt(L"  (%lld bytes)", (long long)v) : L"");
    if (n == "Flags" || n == "ConfigurationHash" || has("Breakdown") || (has("Timeline") && n != "TimelineEnd")) return Fmt(L"0x%llX", (unsigned long long)v);
    return Fmt(L"%lld", (long long)v);
}
static std::vector<KV> DetailRows(int row) {
    static int lastRow = -1, lastMode = -1, lastDone = -1, lastVersion = -1; static std::vector<KV> d;       // it is asked for on every paint
    if (row == lastRow && g_mode == lastMode && g_done == lastDone && g_version == lastVersion) return d;
    lastRow = row; lastMode = g_mode; lastDone = g_done; lastVersion = g_version;
    d.clear();
    const int at = AppOf(row); const srum::App& a = g_data.apps[at]; const AppInfo& i = g_apps[at];
    auto add = [&](const std::wstring& k, const std::wstring& v, Col c = C_TEXT) { if (!v.empty()) d.push_back({ k, v, c }); };
    if (g_mode == RECORDS) {
        const srum::Record& r = g_data.records[row]; const srum::Source& s = g_data.sources[r.source];
        add(L"Type", CellText(row, COL_TYPE)); add(L"Recorded", What(r));
        add(L"Time", FmtTime(r.time)); add(L"Saved by Windows", FmtTime(r.written));
        for (size_t f = 0; f < s.fields.size(); f++) { int64_t v = g_data.pool[r.values + f]; if (v != srum::NOTHING) add(FieldLabel(s.fields[f].name), FieldText(r, s.fields[f], v), v ? C_TEXT : C_DIM); }
        add(L"User", r.user ? g_users[r.user] + (g_users[r.user] == widen(g_data.users[r.user]) ? L"" : L"  (" + widen(g_data.users[r.user]) + L")") : L"");
        add(L"Record number", Fmt(L"%d", r.id)); add(L"Table", widen(s.id));
    }
    if (!at) return d;
    add(L"Name", i.name);
    add(L"Path", i.path.empty() ? a.type == srum::App::Program && a.stamped ? L"Not recorded - Windows only saved the name here" : L"" : i.path + (i.matched ? L"  (not recorded: found by its build time and checksum)" : L""), i.path.empty() ? C_DIM : C_TEXT);
    add(L"Package", widen(a.package));
    if (i.state != State::None) add(L"Status", i.state == State::NoDrive ? L"No drive - the drive of this file is not connected now" : i.state == State::Network ? L"Network - not checked" : StatusText(at), StatusColor(i));
    if (!i.signature.empty()) add(L"Signature", i.signature + (i.signer.empty() ? L"" : L"  (" + i.signer + L")"), SigColor(i));
    if (i.file.lastModified) add(L"File last changed", FmtTime(i.file.lastModified));
    if (i.file.size) add(L"File size", FmtBytes(i.file.size));
    if (a.stamped) {
        bool real = a.built > 123000000000000000ULL && a.built < Now();     // since 1990
        add(L"Build time in the file", FmtTime(a.built) + (real ? L"" : L"  (not a real date, many programs have a number here)"), real ? C_TEXT : C_DIM);
        add(L"Checksum in the file", a.checksum ? Fmt(L"0x%x", a.checksum) : L"None", a.checksum ? C_TEXT : C_DIM);
    }
    if (g_mode == PROGRAMS) {
        const srum::Program& p = g_programs[row];
        add(L"First seen", FmtTime(p.first) + L"  (in the last 24 hours)"); add(L"Last seen", FmtTime(p.last));
        add(L"Users", UserNames(row));
        if (p.sent || p.received) add(L"Network", L"Sent " + FmtBytes(p.sent) + L", received " + FmtBytes(p.received));
        if (p.active) add(L"Active time", FmtSpan(p.active / 10000000));
        if (p.focus) add(L"Window in focus", FmtSpan(p.focus));
        if (p.input) add(L"Keyboard and mouse used", FmtSpan(p.input));
        if (p.bytesRead || p.bytesWritten) add(L"Disk", L"Read " + FmtBytes(p.bytesRead) + L", written " + FmtBytes(p.bytesWritten));
        if (p.cycles) add(L"CPU cycles", Fmt(L"%llu", (unsigned long long)p.cycles));
        std::wstring n;
        for (int k = 0; k < 8; k++) if (p.count[k]) n += (n.empty() ? L"" : L", ") + Fmt(L"%d ", p.count[k]) + Lower(widen(srum::kindName(srum::Kind(k))));
        add(L"Records", n);
    }
    add(L"As recorded", widen(a.recorded));
    if (a.type == srum::App::Program && g_mode == PROGRAMS) {               // the same name in other places, or another build of it
        int n = 0; std::string name = srum::lower(a.name);
        for (auto& o : g_programs) {
            const srum::App& b = g_data.apps[o.app];
            if (o.app == at || b.type != srum::App::Program || srum::lower(b.name) != name || (!b.path.empty() && !b.service.empty())) continue;
            if (++n > 12) { add(L"Same name", L"and more", C_DIM); break; }
            add(L"Same name", (g_apps[o.app].path.empty() ? L"built " + FmtTime(b.built) + Fmt(L", checksum 0x%x", b.checksum) : g_apps[o.app].path) + L"  (last seen " + FmtTime(o.last) + L")", C_DIM);
        }
        std::vector<const srum::Record*> last;
        for (auto& r : g_data.records) if (r.app == at) last.push_back(&r);
        size_t show = std::min<size_t>(last.size(), 20);
        std::partial_sort(last.begin(), last.begin() + show, last.end(), [](const srum::Record* x, const srum::Record* y) { return x->time > y->time; });
        for (size_t k = 0; k < show; k++) add(k ? L" " : L"Newest records", FmtTime(last[k]->time) + L"   " + widen(srum::kindName(g_data.sources[last[k]->source].kind)) + L":  " + What(*last[k]));
    }
    return d;
}
static std::wstring Summary(int row) {
    std::wstring s;
    for (auto& f : DetailRows(row)) s += Fmt(L"%-24ls: ", f.k.c_str()) + f.v + L"\r\n";
    return s;
}

// ============================================================ drawing (Direct2D + DirectWrite, pixel coordinates)
static ID2D1Factory* g_d2d;
static IDWriteFactory* g_dw;
static IWICImagingFactory* g_wic;
static ID2D1HwndRenderTarget* g_rt;
static ID2D1SolidColorBrush* g_br;
static ID2D1Bitmap* g_logo;
static float g_scale = 1.0f;
static int S(float v) { return (int)(v * g_scale + 0.5f); }
static IDWriteTextFormat *fUI, *fBold, *fSmall, *fTitle, *fIcon;
template <class T> static void Rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

static IDWriteTextFormat* MakeFormat(const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size) {
    IDWriteTextFormat* f = nullptr;
    if (FAILED(g_dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size * g_scale, L"en-us", &f)) || !f) return nullptr;
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    IDWriteInlineObject* dots = nullptr;   // text that does not fit ends with "..."
    g_dw->CreateEllipsisTrimmingSign(f, &dots);
    DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
    f->SetTrimming(&tr, dots);
    if (dots) dots->Release();
    return f;
}
static void MakeFonts() {
    for (auto* f : { &fUI, &fBold, &fSmall, &fTitle, &fIcon }) Rel(*f);
    fUI = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 13.5f);
    fBold = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.5f);
    fSmall = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 12.5f);
    fTitle = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 15);
    fIcon = MakeFormat(L"Segoe MDL2 Assets", DWRITE_FONT_WEIGHT_NORMAL, 12);
}
static D2D1_RECT_F RF(const RECT& r) { return { (float)r.left, (float)r.top, (float)r.right, (float)r.bottom }; }
static RECT R(int l, int t, int r, int b) { RECT x = { l, t, r, b }; return x; }
static void Fill(const RECT& r, Col c) { g_br->SetColor(c); g_rt->FillRectangle(RF(r), g_br); }
static void FillRound(const RECT& r, float rad, Col c) { g_br->SetColor(c); g_rt->FillRoundedRectangle({ RF(r), rad * g_scale, rad * g_scale }, g_br); }
static void StrokeRound(const RECT& r, float rad, Col c) {
    g_br->SetColor(c);
    D2D1_RECT_F f = RF(r); f.left += .5f; f.top += .5f; f.right -= .5f; f.bottom -= .5f;
    g_rt->DrawRoundedRectangle({ f, rad * g_scale, rad * g_scale }, g_br, 1);
}
static void Text(RECT r, const std::wstring& s, Col c, IDWriteTextFormat* f, UINT fmt = DT_LEFT) {
    if (!f || s.empty() || r.right <= r.left) return;
    if (fmt & DT_CENTER) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    else if (fmt & DT_RIGHT) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    g_br->SetColor(c);
    g_rt->DrawText(s.c_str(), (UINT32)s.size(), f, RF(r), g_br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}
static int TextW(const std::wstring& s, IDWriteTextFormat* f) {
    IDWriteTextLayout* l = nullptr;
    float w = 0;
    if (f && SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 10000, 100, &l))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(l->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
        l->Release();
    }
    return (int)(w + 0.99f);
}
static void PushClip(const RECT& r) { g_rt->PushAxisAlignedClip(RF(r), D2D1_ANTIALIAS_MODE_ALIASED); }
static void PopClip() { g_rt->PopAxisAlignedClip(); }

static ID2D1Bitmap* IconBitmap(HICON h) {
    if (!h || !g_rt || !g_wic) return nullptr;
    IWICBitmap* wb = nullptr; IWICFormatConverter* cv = nullptr; ID2D1Bitmap* bmp = nullptr;
    if (SUCCEEDED(g_wic->CreateBitmapFromHICON(h, &wb)) && SUCCEEDED(g_wic->CreateFormatConverter(&cv)) &&
        SUCCEEDED(cv->Initialize(wb, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut)))
        g_rt->CreateBitmapFromWicBitmap(cv, nullptr, &bmp);
    Rel(cv); Rel(wb);
    return bmp;
}
static void DropTarget() { Rel(g_logo); Rel(g_br); Rel(g_rt); }
static bool EnsureTarget() {
    if (g_rt) return true;
    RECT rc; GetClientRect(g_hwnd, &rc);
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96, 96);   // 96 = draw in pixels
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rt))) return false;
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    g_rt->CreateSolidColorBrush(C_TEXT, &g_br);
    HICON li = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR);
    g_logo = IconBitmap(li);
    if (li) DestroyIcon(li);
    return g_br != nullptr;
}

// ---------- deferred actions: shell windows never open inside Paint
enum { A_OPEN = 2, A_PROPS, A_URL, A_DETAILS, A_REFRESH, A_CHECKS, A_THISPC, A_VT, A_RECORDS };   // 1 is "copy" in the menu
#define WM_APP_ACTION (WM_APP + 3)
static std::vector<std::pair<int, std::wstring>> g_actions;
static void Defer(int a, const std::wstring& arg = L"") { g_actions.push_back({ a, arg }); PostMessageW(g_hwnd, WM_APP_ACTION, 0, 0); }
static void OpenChecks();
// Looks the file up by its hash; the file itself is not uploaded. Big files take a moment, so not on the window's thread.
static void OpenVirusTotal(const std::wstring& path) {
    Flash(L"Reading the file...");
    std::thread([path] {
        std::string h;
        try { h = fileSha256(path); } catch (...) {}
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);      // some browsers are started through COM
        if (!h.empty()) ShellExecuteW(nullptr, L"open", (L"https://www.virustotal.com/gui/file/" + widen(h)).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else { std::lock_guard<std::recursive_mutex> l(g_m); Flash(L"The file could not be read"); }
        CoUninitialize();
    }).detach();
}
static int g_listScroll = 0, g_infoScroll = 0;
static void SetMode(int mode) { g_mode = mode; g_only = 0; g_dirty = true; g_sel = -1; g_listScroll = g_infoScroll = 0; if (mode == RECORDS) g_fOn[F_NETWORK] = false; }
static void RunActions() {
    std::vector<std::pair<int, std::wstring>> list;
    list.swap(g_actions);
    for (auto& a : list) {
        if (a.first == A_OPEN) OpenInExplorer(a.second);
        else if (a.first == A_URL) ShellExecuteW(nullptr, L"open", a.second.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else if (a.first == A_PROPS) {
            SHELLEXECUTEINFOW se{}; se.cbSize = sizeof(se); se.fMask = SEE_MASK_INVOKEIDLIST; se.hwnd = g_hwnd;
            se.lpVerb = L"properties"; se.lpFile = a.second.c_str(); se.nShow = SW_SHOW;
            if (!ShellExecuteExW(&se)) Flash(L"Could not open the file properties");
        }
        else if (a.first == A_DETAILS) { g_details = !g_details; g_reveal = true; }
        else if (a.first == A_REFRESH) StartLoad();
        else if (a.first == A_CHECKS) OpenChecks();
        else if (a.first == A_VT) OpenVirusTotal(a.second);
        else if (a.first == A_RECORDS) { int app = _wtoi(a.second.c_str()); SetMode(RECORDS); g_only = app; std::fill(g_tOn, g_tOn + T_COUNT, false); std::fill(g_fOn, g_fOn + F_COUNT, false); g_search.clear(); }
        else if (a.first == A_THISPC && !g_loading) { g_live = true; g_source.clear(); StartLoad(); }
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

// ---------- immediate mode input
struct Input { int mx = -1, my = -1, px = -1, py = -1; bool down = false, pressed = false, released = false, dbl = false; int wheel = 0; } in;
static bool g_swallow = false;           // a press that closed the menu must not click what is under it
static int g_focus = 0;                  // focused text box id
static std::wstring* g_focusBuf = nullptr;
static bool g_focusClaimed = false;
static int g_dragId = 0, g_dragStart = 0, g_dragScroll = 0;
enum { ID_SEARCH = 1, DRAG_SPLIT = 10, DRAG_SB_LIST, DRAG_SB_INFO, DRAG_COL };   // DRAG_COL + n: right edge of column n
static std::wstring g_tipText;

// right-click menu (drawn by us)
struct MenuItem { std::wstring label; int kind; std::wstring arg; bool enabled; };   // kind: 0 separator, 1 copy, else the action to run
static RECT g_menuRect{};
static std::vector<MenuItem> g_menuItems;

static bool Pt(const RECT& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static bool Hover(const RECT& r) { return g_dragId == 0 && !g_menuOpen && Pt(r, in.mx, in.my); }
static bool Click(const RECT& r) {
    if (in.released && Pt(r, in.mx, in.my) && Pt(r, in.px, in.py)) { in.released = false; return true; }
    return false;
}
// filled blue button (main action)
static bool PrimaryButton(const RECT& r, const std::wstring& label, bool busy) {
    bool hv = Hover(r), pr = hv && in.down;
    Col c = busy ? Alpha(C_ACCENT, 0.5f) : pr ? Rgb(0.22f, 0.43f, 0.92f) : hv ? Rgb(0.38f, 0.58f, 1.0f) : C_ACCENT;
    FillRound(r, 5, c);
    Text(r, label, Rgb(1, 1, 1, busy ? 0.7f : 1), fUI, DT_CENTER);
    return Click(r) && !busy;
}
static bool Button(const RECT& r, const std::wstring& label) {
    bool hv = Hover(r), pr = hv && in.down;
    FillRound(r, 5, pr ? C_LINE : hv ? C_HOVER : C_PANEL);
    StrokeRound(r, 5, hv ? C_ACCENT : C_LINE);
    Text(r, label, hv ? C_TEXT : C_DIM, fUI, DT_CENTER);
    return Click(r);
}
static void TextBox(int id, const RECT& r, std::wstring& buf, const wchar_t* hint) {
    bool pressedHere = in.pressed && Pt(r, in.px, in.py) && !g_menuOpen;
    if (pressedHere) { g_focus = id; g_focusClaimed = true; }
    bool focused = g_focus == id;
    if (focused) g_focusBuf = &buf;
    FillRound(r, 5, C_BG);
    StrokeRound(r, 5, focused ? C_ACCENT : C_LINE);
    RECT t = R(r.left + S(10), r.top, r.right - S(28), r.bottom);
    if (buf.empty() && !focused) Text(t, hint, C_DIM, fUI);
    else {
        std::wstring shown = buf + (focused ? L"|" : L"");
        Text(t, shown, C_TEXT, fUI, TextW(shown, fUI) > t.right - t.left ? DT_RIGHT : DT_LEFT);
    }
    if (!buf.empty()) {
        RECT x = R(r.right - S(26), r.top, r.right - S(4), r.bottom);
        Text(x, L"\xE711", Hover(x) ? C_TEXT : C_DIM, fIcon, DT_CENTER);
        if (Click(x)) buf.clear();
    }
}
static void Scrollbar(int dragId, const RECT& area, int contentH, int& scroll) {
    int viewH = area.bottom - area.top;
    int maxS = std::max(0, contentH - viewH);
    scroll = std::max(0, std::min(scroll, maxS));
    if (maxS <= 0 || viewH <= 0) return;
    RECT track = R(area.right - S(9), area.top + S(2), area.right - S(3), area.bottom - S(2));
    int trackH = std::max(1, (int)(track.bottom - track.top));
    int th = std::max(S(24), (int)((long long)trackH * viewH / contentH));
    int range = std::max(1, trackH - th);
    RECT hit = R(area.right - S(12), area.top, area.right, area.bottom);
    int ty = track.top + (int)((long long)range * scroll / maxS);
    RECT thumb = R(track.left, ty, track.right, ty + th);
    if (in.pressed && Pt(hit, in.px, in.py) && !g_menuOpen) {
        if (!Pt(thumb, in.px, in.py)) scroll = (int)((long long)(in.py - track.top - th / 2) * maxS / range);
        g_dragId = dragId; g_dragStart = in.py; g_dragScroll = std::max(0, std::min(scroll, maxS)); in.pressed = false;
    }
    if (g_dragId == dragId && in.down) scroll = g_dragScroll + (int)((long long)(in.my - g_dragStart) * maxS / range);
    scroll = std::max(0, std::min(scroll, maxS));
    ty = track.top + (int)((long long)range * scroll / maxS);
    thumb = R(track.left, ty, track.right, ty + th);
    Col c = g_dragId == dragId ? C_ACCENT : Pt(hit, in.mx, in.my) ? Rgb(0.26f, 0.29f, 0.36f) : Rgb(0.20f, 0.22f, 0.28f);
    FillRound(thumb, 3, c);
}
static void Wheel(const RECT& r, int& scroll, int step) {
    if (in.wheel && Pt(r, in.mx, in.my) && !g_menuOpen) { scroll -= in.wheel * step * 3 / WHEEL_DELTA; in.wheel = 0; }
}

// hit lists from the last paint, for right-click
static std::vector<std::pair<RECT, std::wstring>> g_copyHits;
static RECT g_listBody{};
static int g_rowH = 22;

// ---------- top bar: logo + title | search | ... | SRUM Bypass, Refresh, then the filters; returns its height
static const int kBarH = 44, kCtlH = 28, kPad = 12, kFooterH = 24;
static const wchar_t* PILL_NAMES[F_COUNT] = { L"Not on disk", L"On disk", L"Since logon", L"Used network" };
static const wchar_t* PILL_TIPS[F_COUNT] = {
    L"File is no longer at its path: deleted, moved, renamed\nor on a drive that is not connected now.",
    L"File is still at its path.",
    L"Seen since the user's last logon. Windows saves records about once an hour,\nso the newest programs can be missing.",
    L"Programs that sent or received data." };
static const wchar_t* TYPE_NAMES[T_COUNT] = { L"App usage", L"Network", L"Connections", L"Timeline", L"Other" };
static const wchar_t* TYPE_TIPS[T_COUNT] = {
    L"What a program did in about one hour: active time, CPU, disk.",
    L"What a program sent and received in about one hour.",
    L"When the PC was connected to a network, and for how long.",
    L"Runs of a program, to the minute. Usually only the last days are kept.",
    L"Usage periods, notifications, energy and battery.\nEnergy records are hidden until you turn this on: they are about parts of the PC, not programs." };
static Col PillColor(int i) { return i == F_ONDISK ? C_GREEN : i == F_NOTONDISK ? C_RED : C_ACCENT; }

static int DrawTopBar(int w) {
    int bh = S(kBarH), ch = S(kCtlH), cy = (bh - ch) / 2;
    // the two views, then the filters: 0.. are g_fOn, 100.. are g_tOn, 200 is the program whose records are shown
    struct Pill { int id; std::wstring label; RECT r; };
    std::vector<Pill> pills;
    if (g_mode == RECORDS) {
        if (g_only) pills.push_back({ 200, g_apps[g_only].name + L"  \x2715", {} });
        for (int i = 0; i < T_COUNT; i++) pills.push_back({ 100 + i, Fmt(L"%ls  %d", TYPE_NAMES[i], g_tCount[i]), {} });
    }
    for (int i = 0; i < F_COUNT; i++) if (g_mode == PROGRAMS || i != F_NETWORK) pills.push_back({ i, Fmt(L"%ls  %d", PILL_NAMES[i], g_fCount[i]), {} });
    static const wchar_t* views[2] = { L"Programs", L"Records" };
    static const wchar_t* viewTips[2] = { L"One row for each program, with everything Windows recorded about it in the last 24 hours added up.", L"Every single record, in the order of time: what a program did in each hour." };
    RECT vr[2]; int x = S(kPad), y = bh;
    for (int i = 0; i < 2; i++) { int vw = TextW(views[i], fUI) + S(28); vr[i] = R(x, y, x + vw, y + ch); x += vw; }
    x += S(14);
    for (auto& p : pills) {
        int pw = std::min(TextW(p.label, fUI) + S(24), S(300));
        if (x + pw > w - S(kPad)) { x = S(kPad); y += ch + S(6); }
        p.r = R(x, y, x + pw, y + ch); x += pw + S(6);
    }
    int full = y + ch + S(8);
    Fill(R(0, 0, w, full), C_PANEL);
    Fill(R(0, full, w, full + 1), C_LINE);
    x = S(kPad);
    if (g_logo) g_rt->DrawBitmap(g_logo, RF(R(x, (bh - S(22)) / 2, x + S(22), (bh - S(22)) / 2 + S(22))));
    Text(R(x + S(30), 0, x + S(300), bh), APP_NAME, C_TEXT, fTitle);
    int left = x + S(30) + TextW(APP_NAME, fTitle) + S(22), rx = w - S(kPad);
    std::wstring refresh = g_loading ? L"Reading..." : L"Refresh";
    int bw = TextW(refresh, fUI) + S(32);
    if (PrimaryButton(R(rx - bw, cy, rx, cy + ch), refresh, g_loading)) Defer(A_REFRESH);
    rx -= bw + S(8);
    const wchar_t* second = g_live ? L"SRUM Bypass" : L"Back to this PC";
    bw = TextW(second, fUI) + S(28);
    if (Button(R(rx - bw, cy, rx, cy + ch), second) && !g_loading) Defer(g_live ? A_CHECKS : A_THISPC);
    rx -= bw + S(16);
    TextBox(ID_SEARCH, R(left, cy, std::min(left + S(620), rx), cy + ch), g_search, L"Search...");
    FillRound(R(vr[0].left, vr[0].top, vr[1].right, vr[1].bottom), 5, C_BG);
    StrokeRound(R(vr[0].left, vr[0].top, vr[1].right, vr[1].bottom), 5, C_LINE);
    for (int i = 0; i < 2; i++) {
        bool hv = Hover(vr[i]);
        if (g_mode == i) FillRound(vr[i], 5, C_ACCENT);
        Text(vr[i], views[i], g_mode == i ? Rgb(1, 1, 1) : hv ? C_TEXT : C_DIM, fUI, DT_CENTER);
        if (hv) g_tipText = viewTips[i];
        if (Click(vr[i]) && g_mode != i) SetMode(i);
    }
    for (auto& p : pills) {
        const bool type = p.id >= 100 && p.id < 200, only = p.id == 200;
        bool gone = false;
        if (Click(p.r)) {                     // before drawing, so the click shows at once
            g_dirty = true; g_listScroll = 0;
            if (only) { g_only = 0; gone = true; }
            else if (type) g_tOn[p.id - 100] = !g_tOn[p.id - 100];
            else {
                g_fOn[p.id] = !g_fOn[p.id];
                if (p.id == F_ONDISK) g_fOn[F_NOTONDISK] = false;            // these never match together
                if (p.id == F_NOTONDISK) g_fOn[F_ONDISK] = false;
            }
        }
        if (gone) continue;
        bool on = only || (type ? g_tOn[p.id - 100] : g_fOn[p.id]), hv = Hover(p.r);
        Col pc = only || type ? C_ACCENT : PillColor(p.id);
        FillRound(p.r, 14, on ? Alpha(pc, hv ? 0.30f : 0.22f) : hv ? C_HOVER : C_PANEL);
        StrokeRound(p.r, 14, on ? pc : C_LINE);
        Text(R(p.r.left + S(8), p.r.top, p.r.right - S(8), p.r.bottom), p.label, on ? pc : C_TEXT, fUI, DT_CENTER);
        if (hv) g_tipText = only ? L"Only the records of this program. Click to show all." : type ? TYPE_TIPS[p.id - 100] : PILL_TIPS[p.id];
    }
    return full;
}

// ---------- file table
static void ColumnXs(const RECT& r, int* xs) {
    int x = r.left + S(12); const int n = (int)COLS[g_mode].size();
    for (int i = 0; i < n; i++) { xs[i] = x; x += S(g_colW[g_mode][i]); }
    xs[n] = r.right - S(12);
}
static void DrawTable(const RECT& r) {
    FillRound(r, 6, C_PANEL);
    const std::vector<int>& cols = COLS[g_mode]; const int COL_COUNT = (int)cols.size();
    int xs[MAX_COLS + 1];
    ColumnXs(r, xs);
    RECT hdr = R(r.left + 1, r.top + 1, r.right - 1, r.top + S(26));
    static int grab = 0;                     // distance from the mouse to the edge it holds
    for (int i = 0; i < COL_COUNT - 1; i++) {
        if (in.pressed && !g_menuOpen && Pt(g_colEdge[i], in.px, in.py)) { g_dragId = DRAG_COL + i; grab = xs[i + 1] - in.px; in.pressed = in.released = false; }
        if (g_dragId != DRAG_COL + i || !in.down) continue;
        int want = in.mx + grab - xs[i], spare = xs[COL_COUNT] - xs[COL_COUNT - 1] - S(160);      // Path keeps some room
        g_colW[g_mode][i] = std::max(S(40), std::min(xs[i + 1] - xs[i] + std::max(0, spare), want)) / g_scale;
        ColumnXs(r, xs);
    }
    for (int i = 0; i < COL_COUNT; i++) {
        RECT c = R(xs[i] - S(4), hdr.top, xs[i + 1], hdr.bottom);
        bool hv = Hover(c);
        std::wstring label = g_mode == RECORDS && cols[i] == COL_TIME ? L"Time" : COL_NAMES[cols[i]];
        int& sortCol = g_sortCol[g_mode]; bool& sortAsc = g_sortAsc[g_mode];
        if (sortCol == cols[i]) label += sortAsc ? L"  \x25B2" : L"  \x25BC";
        Text(R(xs[i], hdr.top, xs[i + 1] - S(10), hdr.bottom), label, hv || sortCol == cols[i] ? C_TEXT : C_DIM, fBold);
        if (hv && cols[i] == COL_TIME) g_tipText = L"Windows saves records about once an hour: the program was used in the hour before this time.\nTimeline records are exact to the minute.";
        if (hv && cols[i] == COL_ACTIVE) g_tipText = L"Time the program was active, as Windows counts it. If it runs more than once at the same time, it all adds up.";
        if (hv && cols[i] == COL_STATUS) g_tipText = L"Name only: Windows saved this without a path, and no file with the same build was found.";
        if (Click(c)) { if (sortCol == cols[i]) sortAsc = !sortAsc; else { sortCol = cols[i]; sortAsc = !IsNumber(cols[i]); } g_dirty = true; }
    }
    for (int i = 0; i < COL_COUNT - 1; i++) {
        int e = xs[i + 1] - S(6);
        g_colEdge[i] = R(e - S(5), hdr.top, e + S(6), hdr.bottom);
        bool hot = g_dragId == DRAG_COL + i || Hover(g_colEdge[i]);
        Fill(R(e, hdr.top + S(hot ? 2 : 6), e + 1, hdr.bottom - S(hot ? 2 : 6)), hot ? C_ACCENT : C_LINE);
    }
    Fill(R(r.left + 1, hdr.bottom, r.right - 1, hdr.bottom + 1), C_LINE);
    RECT body = R(r.left + 1, hdr.bottom + 1, r.right - 1, r.bottom - S(4));
    g_listBody = body;
    int rowH = S(22); g_rowH = rowH;
    Wheel(body, g_listScroll, rowH);
    int contentH = (int)g_view.size() * rowH;
    if (g_reveal) {
        g_reveal = false;
        int pos = (int)(std::find(g_view.begin(), g_view.end(), g_sel) - g_view.begin()), viewH = body.bottom - body.top;
        if (pos < (int)g_view.size()) g_listScroll = std::min(pos * rowH, std::max(g_listScroll, (pos + 1) * rowH - viewH));
    }
    g_listScroll = std::max(0, std::min(g_listScroll, contentH - (int)(body.bottom - body.top)));
    g_rowHits.clear();
    PushClip(body);
    if (g_view.empty())
        Text(body, g_loading ? L"Reading the SRUM database..." : !g_error.empty() ? g_error : !RowCount() ? L"The SRUM database has no records from the last 24 hours." : L"No entries match the current filters.", g_error.empty() || g_loading ? C_DIM : C_RED, fUI, DT_CENTER);
    for (int n = g_listScroll / rowH; n < (int)g_view.size(); n++) {
        int y = body.top + n * rowH - g_listScroll;
        if (y > body.bottom) break;
        int idx = g_view[n];
        const AppInfo& f = g_apps[AppOf(idx)];
        RECT row = R(body.left, y, body.right - S(12), y + rowH);
        bool sel = idx == g_sel, hv = Hover(row) && Pt(body, in.mx, in.my);
        if (sel) Fill(row, C_ROW_SEL); else if (hv) Fill(row, Rgb(1, 1, 1, 0.055f)); else if (n & 1) Fill(row, Rgb(1, 1, 1, 0.018f));
        if (in.pressed && Pt(row, in.px, in.py) && Pt(body, in.px, in.py) && !g_menuOpen) {
            if (g_sel != idx) { g_sel = idx; g_infoScroll = 0; }
            in.pressed = false;
        }
        if (in.dbl && Pt(row, in.mx, in.my) && Pt(body, in.mx, in.my)) { in.dbl = false; if (IsFile(f)) Defer(A_OPEN, f.path); }
        g_rowHits.push_back({ row, idx });
        for (int i = 0; i < COL_COUNT; i++) {
            Col col = cols[i] == COL_STATUS ? StatusColor(f) : cols[i] == COL_SIG ? SigColor(f) : cols[i] == COL_NAME || cols[i] == COL_WHAT ? C_TEXT : C_DIM;
            Text(R(xs[i], y, xs[i + 1] - S(8), y + rowH), CellText(idx, cols[i]), col, cols[i] == COL_NAME ? fBold : fUI);
        }
    }
    PopClip();
    Scrollbar(DRAG_SB_LIST, body, contentH, g_listScroll);
}

// ---------- details
static void DrawDetails(const RECT& r) {
    FillRound(r, 6, C_PANEL);
    RECT close = R(r.right - S(34), r.top + S(5), r.right - S(10), r.top + S(29));
    if (Hover(close)) { FillRound(close, 4, C_HOVER); g_tipText = L"Close details (Esc)"; }
    Text(close, L"\xE711", Hover(close) ? C_TEXT : C_DIM, fIcon, DT_CENTER);
    if (Click(close)) Defer(A_DETAILS);
    if (g_sel < 0 || g_sel >= (int)RowCount()) {
        Text(r, L"Select an entry above to see its details.", C_DIM, fUI, DT_CENTER);
        return;
    }
    Text(R(r.left + S(14), r.top + S(6), r.right - S(40), r.top + S(30)), L"DETAILS", C_DIM, fBold);
    RECT body = R(r.left + 1, r.top + S(34), r.right - 1, r.bottom - S(6));
    auto rows = DetailRows(g_sel);
    int rh = S(22), kw = S(200);
    Wheel(body, g_infoScroll, rh);
    g_infoScroll = std::max(0, std::min(g_infoScroll, (int)rows.size() * rh - (int)(body.bottom - body.top)));
    PushClip(body);
    for (size_t i = 0; i < rows.size(); i++) {
        int y = body.top + (int)i * rh - g_infoScroll;
        if (y + rh <= body.top || y >= body.bottom) continue;
        RECT row = R(body.left + S(6), y, body.right - S(14), y + rh);
        if (Hover(row) && Pt(body, in.mx, in.my)) FillRound(row, 4, Rgb(1, 1, 1, 0.055f));
        Text(R(row.left + S(8), y, row.left + kw, y + rh), rows[i].k, C_DIM, fUI);
        Text(R(row.left + kw, y, row.right - S(6), y + rh), rows[i].v, rows[i].c, fUI);
        g_copyHits.push_back({ R(row.left, std::max(y, (int)body.top), row.right, std::min(y + rh, (int)body.bottom)), rows[i].v });
    }
    PopClip();
    Scrollbar(DRAG_SB_INFO, body, (int)rows.size() * rh, g_infoScroll);
}

// ---------- footer: status | made by Nors
static void DrawFooter(int w, int h) {
    int fh = S(kFooterH), top = h - fh;
    Fill(R(0, top, w, h), C_PANEL);
    Fill(R(0, top, w, top + 1), C_LINE);
    std::wstring s;
    if (g_loading) s = L"Reading the SRUM database...";
    else {
        s = Fmt(L"Showing %zu / %zu", g_view.size(), RowCount());
        s += g_live ? L"   |   Last 24 hours" : L"   |   Last 24 hours of the file";
        if (g_facts.newest) s += L"   |   Newest record: " + FmtTime(g_facts.newest).substr(0, 16);
        if (!g_live) s += L"   |   Copied file, not checked on this PC: " + g_source;
        if (g_done < g_total) s += Fmt(L"   |   Checking files %d / %d", g_done.load(), g_total.load());
        if (!g_warning.empty()) s += L"   |   " + g_warning;
    }
    if (!g_flash.empty() && GetTickCount() - g_flashTick < 1600) s = g_flash;
    Text(R(S(kPad), top, w - S(260), h), s, C_DIM, fSmall);
    int wn = TextW(L"Nors", fUI), wb = TextW(L"made by ", fUI);
    RECT nors = R(w - S(kPad) - wn, top, w - S(kPad), h);
    Text(R(nors.left - wb, top, nors.left + 1, h), L"made by ", C_DIM, fUI);
    Text(R(nors.left, top, nors.right + 2, h), L"Nors", C_ACCENT, fUI);
    if (Hover(nors)) { Fill(R(nors.left, h - S(5), nors.right, h - S(4)), C_ACCENT); g_tipText = L"github.com/norsdev1"; }
    if (Click(nors)) Defer(A_URL, L"https://github.com/norsdev1");
}

// ---------- right-click menu
static void OpenMenu(int x, int y) {
    g_menuItems.clear();
    for (auto& h : g_rowHits) {
        if (!Pt(h.first, x, y) || !Pt(g_listBody, x, y) || h.second >= (int)RowCount()) continue;
        g_sel = h.second;
        const int app = AppOf(g_sel); const AppInfo& f = g_apps[app];
        g_menuItems = {
            { g_details ? L"Close details" : L"Show details", A_DETAILS, L"", true },
            { L"Show only its records", A_RECORDS, std::to_wstring(app), app != 0 && (g_mode == PROGRAMS || g_only != app) },
            { L"", 0, L"", false },
            { L"Copy details", 1, Summary(g_sel), true },
            { L"Copy name", 1, f.name, app != 0 },
            { L"Copy path", 1, f.path, !f.path.empty() },
            { L"", 0, L"", false },
            { L"Open folder", A_OPEN, f.path, g_live && IsFile(f) },
            { L"Properties", A_PROPS, f.path, g_live && OnDisk(f) },
            { L"View on VirusTotal", A_VT, f.path, g_live && OnDisk(f) },
        };
        break;
    }
    if (g_menuItems.empty())
        for (auto& h : g_copyHits)
            if (Pt(h.first, x, y)) { g_menuItems = { { L"Copy", 1, h.second, !h.second.empty() } }; break; }
    if (g_menuItems.empty()) { g_menuOpen = false; return; }
    int mw = S(150), mh = S(8);
    for (auto& it : g_menuItems) { mw = std::max(mw, TextW(it.label, fUI) + S(40)); mh += it.kind ? S(26) : S(9); }
    RECT rc; GetClientRect(g_hwnd, &rc);
    int mx = std::max(4, std::min(x, (int)rc.right - mw - 4)), my = std::max(4, std::min(y, (int)rc.bottom - mh - 4));
    g_menuRect = R(mx, my, mx + mw, my + mh);
    g_menuOpen = true;
}
static int MenuItemAt(int x, int y, RECT* out) {
    int iy = g_menuRect.top + S(4), hit = -1;
    for (int i = 0; i < (int)g_menuItems.size(); i++) {
        int ih = g_menuItems[i].kind ? S(26) : S(9);
        RECT r = R(g_menuRect.left + S(4), iy, g_menuRect.right - S(4), iy + ih);
        if (out) out[i] = r;
        if (hit < 0 && x >= 0 && Pt(r, x, y)) hit = i;
        iy += ih;
    }
    return hit;
}
static void MenuPress() {   // a press while the menu is open: run the item under it, or just close the menu
    int i = Pt(g_menuRect, in.px, in.py) ? MenuItemAt(in.px, in.py, nullptr) : -1;
    if (i >= 0) {
        const MenuItem& it = g_menuItems[i];
        if (!it.enabled || !it.kind) return;   // keep the menu open on a separator or a grey item
        if (it.kind == 1) CopyText(it.arg); else Defer(it.kind, it.arg);
    }
    g_menuOpen = false;
}
static void DrawMenu() {
    if (!g_menuOpen) return;
    FillRound(g_menuRect, 6, C_PANEL);
    StrokeRound(g_menuRect, 6, C_LINE);
    std::vector<RECT> rs(g_menuItems.size());
    int hot = Pt(g_menuRect, in.mx, in.my) ? MenuItemAt(in.mx, in.my, rs.data()) : (MenuItemAt(-1, -1, rs.data()), -1);
    for (size_t i = 0; i < g_menuItems.size(); i++) {
        const MenuItem& it = g_menuItems[i];
        RECT r = rs[i];
        if (!it.kind) { Fill(R(r.left + S(6), (r.top + r.bottom) / 2, r.right - S(6), (r.top + r.bottom) / 2 + 1), C_LINE); continue; }
        if ((int)i == hot && it.enabled) FillRound(r, 4, Alpha(C_ACCENT, 0.30f));
        Text(R(r.left + S(10), r.top, r.right - S(10), r.bottom), it.label, it.enabled ? C_TEXT : Alpha(C_DIM, 0.6f), fUI);
    }
}
static void DrawTip(int w, int h) {
    if (g_tipText.empty() || g_menuOpen) return;
    auto lines = SplitLines(g_tipText);
    int tw = 0;
    for (auto& l : lines) tw = std::max(tw, TextW(l, fUI));
    tw += S(20);
    int lh = S(18), th = (int)lines.size() * lh + S(12);
    int tx = std::max(4, std::min(in.mx + S(14), w - tw - 4)), ty = in.my + S(20);
    if (ty + th > h - 4) ty = in.my - th - S(6);
    RECT r = R(tx, ty, tx + tw, ty + th);
    FillRound(r, 5, C_HOVER);
    StrokeRound(r, 5, C_LINE);
    for (size_t i = 0; i < lines.size(); i++) Text(R(tx + S(10), ty + S(6) + (int)i * lh, tx + tw - S(6), ty + S(6) + (int)(i + 1) * lh), lines[i], C_TEXT, fUI);
}

static void Paint() {
    if (!EnsureTarget()) return;
    RECT rc; GetClientRect(g_hwnd, &rc);
    int w = rc.right, h = rc.bottom;
    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(C_BG);
    g_tipText.clear();
    g_copyHits.clear();
    g_focusBuf = nullptr;
    g_focusClaimed = false;
    if (g_menuOpen && in.pressed) { MenuPress(); in.pressed = in.dbl = in.released = false; g_swallow = in.down; }   // a fast click is already released here
    bool clicked = in.pressed;
    bool acted = in.pressed || in.released || in.dbl || in.wheel;
    if (w > 0 && h > 0) {
        BuildView();                         // the filters show how many rows they match
        int barH = DrawTopBar(w);
        BuildView();
        int y = barH + S(8);
        int mainBottom = h - S(kFooterH) - S(6);
        g_splitRectY = R(0, 0, 0, 0);
        if (!g_details) DrawTable(R(S(kPad), y, w - S(kPad), mainBottom));
        else {
            int avail = std::max(1, mainBottom - y);
            int listH = std::max(S(120), std::min(avail - S(110), (int)(avail * g_split)));
            RECT list = R(S(kPad), y, w - S(kPad), y + listH);
            RECT splitter = R(S(kPad), list.bottom, w - S(kPad), list.bottom + S(8));
            g_splitRectY = splitter;
            if (in.pressed && Pt(splitter, in.px, in.py) && !g_menuOpen) { g_dragId = DRAG_SPLIT; in.pressed = false; }
            if (g_dragId == DRAG_SPLIT && in.down) g_split = std::max(0.2f, std::min(0.85f, (float)(in.my - y) / avail));
            DrawTable(list);
            DrawDetails(R(S(kPad), splitter.bottom, w - S(kPad), mainBottom));
        }
        DrawFooter(w, h);
        DrawMenu();
        DrawTip(w, h);
    }
    if (clicked && !g_focusClaimed) g_focus = 0;
    if (g_focus == 0) g_focusBuf = nullptr;
    in.pressed = in.released = in.dbl = false;
    in.wheel = 0;
    if (!in.down) g_dragId = 0;              // a fast click can be over before its drag starts
    if (acted) InvalidateRect(g_hwnd, nullptr, FALSE);   // a click changes things after they were drawn: draw the result
    if (g_rt->EndDraw() == (HRESULT)D2DERR_RECREATE_TARGET) DropTarget();
}

// ---------- SRUM Bypass Checks window
#define WM_APP_CHECKS (WM_APP + 4)
static std::vector<Check> g_chk;
static bool g_chkRunning = false;
static int g_chkSel = 0, g_chkHover = -1, g_chkBtnHover = -1, g_chkScroll = 0;
static HWND g_chkWnd;
static ID2D1HwndRenderTarget* g_rtC;
static ID2D1SolidColorBrush* g_brC;

static void RunChecksAsync() {
    std::lock_guard<std::recursive_mutex> l(g_m);
    if (g_chkRunning) return;
    g_chkRunning = true;
    std::thread([f = g_facts] {
        auto* v = new std::vector<Check>();
        try { *v = RunChecks(f); } catch (...) {}
        PostMessageW(g_hwnd, WM_APP_CHECKS, 0, (LPARAM)v);
    }).detach();
}
struct ChkLayout { RECT table, details, rerun, close; int rowH, hdrH; };
static ChkLayout ChkLay() {
    RECT rc; GetClientRect(g_chkWnd, &rc);
    ChkLayout L;
    int p = S(10), n = std::max(4, (int)g_chk.size());
    L.hdrH = S(26); L.rowH = S(26);
    L.table = R(p, p, rc.right - p, p + L.hdrH + n * L.rowH + S(6));
    int by = rc.bottom - p - S(28);
    L.rerun = R(p, by, p + S(90), by + S(28));
    L.close = R(rc.right - p - S(90), by, rc.right - p, by + S(28));
    L.details = R(p, L.table.bottom + S(8), rc.right - p, by - S(8));
    return L;
}
static int ChkRowAt(const ChkLayout& L, int x, int y) {
    int i = (y - L.table.top - L.hdrH) / std::max(1, L.rowH);
    return Pt(L.table, x, y) && y >= L.table.top + L.hdrH && i >= 0 && i < (int)g_chk.size() ? i : -1;
}
static void PaintChk() {
    if (!g_rtC) {
        RECT rc; GetClientRect(g_chkWnd, &rc);
        auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96, 96);
        if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_chkWnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rtC))) return;
        g_rtC->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        g_rtC->CreateSolidColorBrush(C_TEXT, &g_brC);
        if (!g_brC) { Rel(g_rtC); return; }
    }
    auto saveRt = g_rt; auto saveBr = g_br;   // the helpers draw on g_rt/g_br; point them at this window for now
    g_rt = g_rtC; g_br = g_brC;
    ChkLayout L = ChkLay();
    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(C_BG);
    FillRound(L.table, 6, C_PANEL);
    int cx[4] = { L.table.left + S(10), L.table.left + S(80), L.table.left + S(400), L.table.right - S(10) };
    const wchar_t* heads[3] = { L"Status", L"Check", L"Result" };
    for (int i = 0; i < 3; i++) Text(R(cx[i], L.table.top, cx[i + 1] - S(8), L.table.top + L.hdrH), heads[i], C_DIM, fBold);
    Fill(R(L.table.left, L.table.top + L.hdrH, L.table.right, L.table.top + L.hdrH + 1), C_LINE);
    if (g_chkRunning) Text(R(L.table.left, L.table.top + L.hdrH, L.table.right, L.table.bottom), L"Checking...", C_DIM, fUI, DT_CENTER);
    for (int i = 0; i < (int)g_chk.size() && !g_chkRunning; i++) {
        int y = L.table.top + L.hdrH + 1 + i * L.rowH;
        RECT row = R(L.table.left + 1, y, L.table.right - 1, y + L.rowH);
        if (i == g_chkSel) Fill(row, C_ROW_SEL); else if (i == g_chkHover) Fill(row, Rgb(1, 1, 1, 0.055f));
        const Check& c = g_chk[i];
        Col col = c.status == 0 ? C_GREEN : c.status == 1 ? C_RED : C_AMBER;
        Text(R(cx[0], y, cx[1] - S(8), y + L.rowH), c.status == 0 ? L"OK" : c.status == 1 ? L"FAIL" : L"WARN", col, fBold);
        Text(R(cx[1], y, cx[2] - S(8), y + L.rowH), c.name, col, fUI);
        Text(R(cx[2], y, cx[3], y + L.rowH), c.result, col, fUI);
    }
    FillRound(L.details, 6, C_PANEL);
    if (!g_chkRunning && g_chkSel >= 0 && g_chkSel < (int)g_chk.size()) {
        const Check& c = g_chk[g_chkSel];
        std::vector<std::wstring> lines = { c.name, std::wstring(50, L'-'), c.result, L"" };
        for (auto& l : SplitLines(c.detail)) lines.push_back(l);
        int lh = S(18), top = L.details.top + S(8);
        RECT area = R(L.details.left, top, L.details.right, L.details.bottom - S(6));
        int maxS = std::max(0, (int)lines.size() * lh - (int)(area.bottom - area.top));
        g_chkScroll = std::max(0, std::min(g_chkScroll, maxS));
        PushClip(area);
        for (size_t i = 0; i < lines.size(); i++) {
            int y = top + (int)i * lh - g_chkScroll;
            if (y + lh < area.top || y > area.bottom) continue;
            Col col = i == 1 ? C_LINE : (i == 0 ? C_TEXT : (lines[i].rfind(L"    ", 0) == 0 ? C_DIM : C_TEXT));
            Text(R(L.details.left + S(12), y, L.details.right - S(16), y + lh), lines[i], col, i == 0 ? fBold : fUI);
        }
        PopClip();
        if (maxS > 0) {
            int th = std::max(S(24), (int)((long long)(area.bottom - area.top) * (area.bottom - area.top) / ((int)lines.size() * lh)));
            int ty = area.top + (int)((long long)(area.bottom - area.top - th) * g_chkScroll / maxS);
            FillRound(R(area.right - S(9), ty, area.right - S(3), ty + th), 3, Rgb(0.20f, 0.22f, 0.28f));
        }
    }
    for (int i = 0; i < 2; i++) {
        RECT b = i == 0 ? L.rerun : L.close;
        bool hv = g_chkBtnHover == i;
        FillRound(b, 5, hv ? C_HOVER : C_PANEL);
        StrokeRound(b, 5, hv ? C_ACCENT : C_LINE);
        Text(b, i == 0 ? L"Re-run" : L"Close", hv ? C_TEXT : C_DIM, fUI, DT_CENTER);
    }
    if (g_rt->EndDraw() == (HRESULT)D2DERR_RECREATE_TARGET) { Rel(g_brC); Rel(g_rtC); }
    g_rt = saveRt; g_br = saveBr;
}
static LRESULT CALLBACK ChkProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: ValidateRect(h, nullptr); PaintChk(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: if (g_rtC) g_rtC->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l))); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = { (LONG)S(560), (LONG)S(400) }; return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 }; TrackMouseEvent(&t);
        ChkLayout L = ChkLay();
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        g_chkHover = ChkRowAt(L, x, y);
        g_chkBtnHover = Pt(L.rerun, x, y) ? 0 : Pt(L.close, x, y) ? 1 : -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE: g_chkHover = g_chkBtnHover = -1; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        ChkLayout L = ChkLay();
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l), i = ChkRowAt(L, x, y);
        if (i >= 0 && i != g_chkSel) { g_chkSel = i; g_chkScroll = 0; }
        if (Pt(L.rerun, x, y)) RunChecksAsync();
        if (Pt(L.close, x, y)) { PostMessageW(h, WM_CLOSE, 0, 0); return 0; }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL: g_chkScroll -= GET_WHEEL_DELTA_WPARAM(w) * S(18) * 3 / WHEEL_DELTA; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { DestroyWindow(h); return 0; }
        if ((w == VK_UP || w == VK_DOWN) && !g_chk.empty()) {
            g_chkSel = std::max(0, std::min((int)g_chk.size() - 1, g_chkSel + (w == VK_DOWN ? 1 : -1)));
            g_chkScroll = 0;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: Rel(g_brC); Rel(g_rtC); g_chkWnd = nullptr; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void OpenChecks() {
    if (!g_chkWnd) {
        HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(g_hwnd, GWLP_HINSTANCE);
        g_chkWnd = CreateWindowExW(0, L"SrumViewerChecks", L"SRUM Bypass Checks", WS_OVERLAPPEDWINDOW,
                                   CW_USEDEFAULT, CW_USEDEFAULT, S(860), S(650), g_hwnd, nullptr, inst, nullptr);
        if (!g_chkWnd) return;
        BOOL dark = TRUE; DwmSetWindowAttribute(g_chkWnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        ShowWindow(g_chkWnd, SW_SHOW);
    } else SetForegroundWindow(g_chkWnd);
    RunChecksAsync();
    InvalidateRect(g_chkWnd, nullptr, FALSE);
}

// ============================================================ window
static void SelectRelative(int d) {
    if (g_view.empty()) return;
    int pos = -1;
    for (int i = 0; i < (int)g_view.size(); i++) if (g_view[i] == g_sel) pos = i;
    pos = pos < 0 ? 0 : std::max(0, std::min((int)g_view.size() - 1, pos + d));
    g_sel = g_view[pos];
    g_infoScroll = 0;
    int viewH = g_listBody.bottom - g_listBody.top;
    if (pos * g_rowH < g_listScroll) g_listScroll = pos * g_rowH;
    if ((pos + 1) * g_rowH > g_listScroll + viewH) g_listScroll = (pos + 1) * g_rowH - viewH;
}

static std::wstring ExePath() { wchar_t p[MAX_PATH] = {}; GetModuleFileNameW(nullptr, p, MAX_PATH); return p; }

// crash log: if something still goes wrong, the user can send us this file
static LONG WINAPI CrashLog(EXCEPTION_POINTERS* ep) {
    std::wstring s = Fmt(L"SrumViewer %ls crashed\r\n", APP_VERSION);
    SYSTEMTIME st; GetLocalTime(&st);
    s += Fmt(L"Time: %04u-%02u-%02u %02u:%02u:%02u\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (ep && ep->ExceptionRecord) {
        void* addr = ep->ExceptionRecord->ExceptionAddress;
        HMODULE mod = nullptr; wchar_t mn[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &mod)) GetModuleFileNameW(mod, mn, MAX_PATH);
        s += Fmt(L"Exception: 0x%08lX\r\nModule: %ls\r\nOffset: 0x%llX\r\n", ep->ExceptionRecord->ExceptionCode, mn, (unsigned long long)((ULONG_PTR)addr - (ULONG_PTR)mod));
    } else s += L"Unhandled C++ exception\r\n";
    std::string u = narrow(s);
    HANDLE h = CreateFileW((DirOf(ExePath()) + L"\\SrumViewer-error.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) { DWORD wr; WriteFile(h, u.data(), (DWORD)u.size(), &wr, nullptr); CloseHandle(h); }
    return EXCEPTION_EXECUTE_HANDLER;
}

static LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    std::unique_lock<std::recursive_mutex> lock(g_m);
    switch (msg) {
    case WM_CREATE: g_hwnd = hw; SetTimer(hw, 1, 150, nullptr); return 0;
    case WM_SIZE: if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp))); g_menuOpen = false; InvalidateRect(hw, nullptr, FALSE); return 0;
    case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1120); mm->ptMinTrackSize.y = S(640); return 0; }
    case WM_DPICHANGED: {
        g_scale = HIWORD(wp) / 96.0f; MakeFonts();
        RECT* r = (RECT*)lp;
        SetWindowPos(hw, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && !g_menuOpen) {
            POINT p; GetCursorPos(&p); ScreenToClient(hw, &p);
            if (g_dragId == DRAG_SPLIT || (!g_dragId && Pt(g_splitRectY, p.x, p.y))) { SetCursor(LoadCursor(nullptr, IDC_SIZENS)); return TRUE; }
            bool edge = g_dragId >= DRAG_COL;
            for (auto& e : g_colEdge) edge = edge || (!g_dragId && Pt(e, p.x, p.y));
            if (edge) { SetCursor(LoadCursor(nullptr, IDC_SIZEWE)); return TRUE; }
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { ValidateRect(hw, nullptr); Paint(); return 0; }
    case WM_DISPLAYCHANGE: InvalidateRect(hw, nullptr, FALSE); return 0;
    case WM_TIMER:
        if (g_loading || g_done < g_total || (GetTickCount() - g_flashTick < 1800)) InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_APP_ACTION: RunActions(); return 0;
    case WM_APP_LOADED:
        g_menuOpen = false; g_rowHits.clear(); g_copyHits.clear();
        g_listScroll = g_infoScroll = 0;
        BuildView();
        if (!g_view.empty()) g_sel = g_view[0];
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_APP_CHECKS: {
        auto* v = (std::vector<Check>*)lp;
        g_chk = std::move(*v); delete v;
        g_chkRunning = false; g_chkSel = 0; g_chkScroll = 0;
        if (g_chkWnd) InvalidateRect(g_chkWnd, nullptr, FALSE);
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t p[2048] = L"";
        DragQueryFileW((HDROP)wp, 0, p, 2048); DragFinish((HDROP)wp);
        if (p[0] && !g_loading) { if (g_chkWnd) DestroyWindow(g_chkWnd); g_live = false; g_source = p; StartLoad(); }
        return 0;
    }
    case WM_APP_FILEINFO: InvalidateRect(hw, nullptr, FALSE); return 0;
    case WM_MOUSEMOVE: {
        in.mx = GET_X_LPARAM(lp); in.my = GET_Y_LPARAM(lp);
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hw, 0 }; TrackMouseEvent(&t);
        InvalidateRect(hw, nullptr, FALSE); return 0;
    }
    case WM_MOUSELEAVE: if (!g_dragId) { in.mx = in.my = -1; InvalidateRect(hw, nullptr, FALSE); } return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        in.mx = in.px = GET_X_LPARAM(lp); in.my = in.py = GET_Y_LPARAM(lp);
        in.down = true; in.pressed = true; if (msg == WM_LBUTTONDBLCLK) in.dbl = true;
        SetCapture(hw); InvalidateRect(hw, nullptr, FALSE); return 0;
    case WM_LBUTTONUP:
        in.mx = GET_X_LPARAM(lp); in.my = GET_Y_LPARAM(lp);
        in.down = false;
        if (!g_dragId && !g_swallow) in.released = true;
        g_swallow = false;
        g_dragId = 0; ReleaseCapture(); InvalidateRect(hw, nullptr, FALSE); return 0;
    case WM_CAPTURECHANGED: in.down = false; g_dragId = 0; return 0;
    case WM_RBUTTONDOWN: OpenMenu(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); InvalidateRect(hw, nullptr, FALSE); return 0;
    case WM_MOUSEWHEEL: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(hw, &p);
        in.mx = p.x; in.my = p.y; in.wheel += GET_WHEEL_DELTA_WPARAM(wp);
        g_menuOpen = false;
        InvalidateRect(hw, nullptr, FALSE); return 0;
    }
    case WM_CHAR:
        if (g_focus && g_focusBuf) {
            wchar_t ch = (wchar_t)wp;
            if (ch == 8) { if (!g_focusBuf->empty()) g_focusBuf->pop_back(); }
            else if (ch == 127) g_focusBuf->clear();       // ctrl+backspace
            else if (ch >= 32 && g_focusBuf->size() < 256) g_focusBuf->push_back(ch);
            g_listScroll = 0;
            InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN: {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (wp == VK_ESCAPE) {
            if (g_menuOpen) g_menuOpen = false;
            else if (g_focusBuf && !g_focusBuf->empty()) g_focusBuf->clear();
            else if (g_focus) g_focus = 0;
            else g_details = false;
        }
        else if (wp == VK_F5) Defer(A_REFRESH);
        else if (ctrl && wp == 'F') g_focus = ID_SEARCH;
        else if (ctrl && wp == 'V' && g_focus && g_focusBuf) {
            if (OpenClipboard(hw)) {
                HANDLE h = GetClipboardData(CF_UNICODETEXT);
                const wchar_t* p = h ? (const wchar_t*)GlobalLock(h) : nullptr;
                if (p) { std::wstring t = p; GlobalUnlock(h); for (wchar_t ch : t) if (ch >= 32 && g_focusBuf->size() < 256) g_focusBuf->push_back(ch); }
                CloseClipboard();
            }
        }
        else if (wp == VK_RETURN && g_sel >= 0) Defer(A_DETAILS);
        else if (ctrl && wp == 'C' && !g_focus && g_sel >= 0 && g_sel < (int)RowCount()) CopyText(Summary(g_sel));
        else if (wp == VK_UP) SelectRelative(-1);
        else if (wp == VK_DOWN) SelectRelative(1);
        else if (wp == VK_PRIOR) SelectRelative(-10);
        else if (wp == VK_NEXT) SelectRelative(10);
        else if (wp == VK_HOME && !g_focus) SelectRelative(-1000000);
        else if (wp == VK_END && !g_focus) SelectRelative(1000000);
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    lock.unlock();   // DefWindowProc runs the whole move/resize loop: the file checks must not wait for it
    return DefWindowProcW(hw, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int) {
    SetUnhandledExceptionFilter(CrashLog);
    std::set_terminate([] { CrashLog(nullptr); TerminateProcess(GetCurrentProcess(), 1); });
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);   // no "insert a disk" popups from empty card readers
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void**)&g_wic);
    if (!g_d2d || !g_dw) { MessageBoxW(nullptr, L"Could not start Direct2D.", APP_NAME, MB_ICONERROR); return 1; }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc; wc.hInstance = hi;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"SrumViewer";
    RegisterClassExW(&wc);
    WNDCLASSEXW cc = wc;
    cc.lpfnWndProc = ChkProc; cc.lpszClassName = L"SrumViewerChecks";
    RegisterClassExW(&cc);

    HDC sdc = GetDC(nullptr); g_scale = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0f; ReleaseDC(nullptr, sdc);
    MakeFonts();
    HWND hw = CreateWindowExW(0, wc.lpszClassName, APP_NAME, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, S(1400), S(820), nullptr, nullptr, hi, nullptr);
    if (!hw) return 1;
    typedef UINT(WINAPI * PFN_Dpi)(HWND);
    if (auto f = (PFN_Dpi)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")) { float s = f(hw) / 96.0f; if (s > 0 && s != g_scale) { g_scale = s; MakeFonts(); } }
    BOOL dark = TRUE;   // dark title bar (Win10 20H1+ / Win11)
    DwmSetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    g_live = argc < 2;
    if (!g_live) g_source = argv[1];
    // files can be dropped on the window, also from the not elevated Explorer
    DragAcceptFiles(hw, TRUE);
    for (UINT msg : { (UINT)WM_DROPFILES, (UINT)WM_COPYDATA, 0x0049u }) ChangeWindowMessageFilterEx(hw, msg, MSGFLT_ALLOW, nullptr);
    StartLoad();
    ShowWindow(hw, SW_SHOWDEFAULT);
    UpdateWindow(hw);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    // Not ExitProcess: the C runtime then still destroys the globals, and a finished but not joined g_worker ends in std::terminate.
    // Nothing is left to save here, and background threads may still be using that data.
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
