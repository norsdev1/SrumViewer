// "SRUM Bypass" checks: signs that the SRUM database was deleted, replaced or kept from recording.
#pragma once
#include "common.h"
#include <winioctl.h>
#include <set>

struct Check { int status = 0; std::wstring name, result, detail; };   // status: 0 OK, 1 FAIL, 2 WARN
struct RecordFacts {                                                   // from the loaded database
    std::wstring error;
    bool read = false, logs = false; int damaged = 0; size_t records = 0;
    ULONGLONG made = 0, first = 0, oldest = 0, newest = 0;             // made: by the header of the database; first: of any kind; oldest and newest: app and network usage only
    int appUse = 0, network = 0;
    std::vector<srum::ClockJump> jumps;
};
static const ULONGLONG DAY = 864000000000ULL, HOUR = DAY / 24;          // in FILETIME units
static const wchar_t* TWEAK_NOTE = L"\nTweak, cleaning and debloat programs also do this, so it is not proof by itself.";
static const wchar_t* EXTENSIONS = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SRUM\\Extensions";

static bool RegDword(const std::wstring& key, const wchar_t* val, DWORD& out) {
    DWORD sz = sizeof(out);
    return RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), val, RRF_RT_REG_DWORD, nullptr, &out, &sz) == ERROR_SUCCESS;
}
static ULONGLONG WindowsInstallTime() {   // a big Windows update counts as an install too
    DWORD t = 0;
    return RegDword(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"InstallDate", t) && t ? (t + 11644473600ULL) * 10000000ULL : 0;
}
static ULONGLONG Now() { FILETIME f; GetSystemTimeAsFileTime(&f); return FtToU(f); }
static ULONGLONG BootTime() { return Now() - GetTickCount64() * 10000ULL; }     // with Fast Startup, turning the PC off does not count

// The change journal of the Windows drive. If it cannot be opened, the check says why.
static HANDLE OpenJournal(USN_JOURNAL_DATA& jd, Check& c) {
    wchar_t win[MAX_PATH] = L"C:\\Windows"; GetWindowsDirectoryW(win, MAX_PATH);
    HANDLE hv = CreateFileW((L"\\\\.\\" + std::wstring(win, 2)).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD br = 0;
    if (hv != INVALID_HANDLE_VALUE && DeviceIoControl(hv, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &jd, sizeof(jd), &br, nullptr)) return hv;
    DWORD e = GetLastError();
    if (hv != INVALID_HANDLE_VALUE) CloseHandle(hv);
    bool off = e == ERROR_JOURNAL_NOT_ACTIVE || e == ERROR_JOURNAL_DELETE_IN_PROGRESS;
    c.status = 2; c.result = off ? L"Journal is off" : L"Could not check";
    c.detail = off ? L"The change journal of the Windows drive was deleted or turned off, so deletions cannot be seen." : Fmt(L"The change journal could not be read (error %lu).", e);
    return INVALID_HANDLE_VALUE;
}

static ULONGLONG FolderId(const std::wstring& path) {      // 0 if it does not exist
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION i{};
    if (h == INVALID_HANDLE_VALUE) return 0;
    GetFileInformationByHandle(h, &i); CloseHandle(h);
    return (ULONGLONG)i.nFileIndexHigh << 32 | i.nFileIndexLow;
}
static Check DeletedCheck() {
    Check c; c.name = L"Database deleted"; c.status = 2; c.result = L"Could not check";
    USN_JOURNAL_DATA jd{}; DWORD br = 0;
    HANDLE hv = OpenJournal(jd, c);
    if (hv == INVALID_HANDLE_VALUE) return c;
    const ULONGLONG folder = FolderId(srumFolder()), sys = FolderId(DirOf(srumFolder()));
    READ_USN_JOURNAL_DATA rd{}; rd.StartUsn = jd.FirstUsn; rd.ReasonMask = 0xFFFFFFFF; rd.UsnJournalID = jd.UsnJournalID;
    std::vector<BYTE> buf(1 << 20);
    std::set<std::pair<ULONGLONG, bool>> seen;   // (file id, renamed): a delete is written more than once
    ULONGLONG first = 0; int found = 0;
    std::wstring list;
    while (DeviceIoControl(hv, FSCTL_READ_USN_JOURNAL, &rd, sizeof(rd), buf.data(), (DWORD)buf.size(), &br, nullptr) && br > sizeof(USN)) {
        USN next = *(USN*)buf.data();
        for (DWORD off = sizeof(USN); off + sizeof(USN_RECORD) <= br;) {
            auto* r = (USN_RECORD*)(buf.data() + off);
            if (r->RecordLength == 0 || off + r->RecordLength > br) break;
            if (r->MajorVersion == 2) {
                if (!first) first = (ULONGLONG)r->TimeStamp.QuadPart;
                bool gone = r->Reason & USN_REASON_FILE_DELETE, moved = r->Reason & USN_REASON_RENAME_OLD_NAME;
                if ((gone || moved) && r->FileNameLength <= 18) {
                    std::wstring name((const wchar_t*)((const BYTE*)r + r->FileNameOffset), r->FileNameLength / 2), n = Lower(name);
                    // only in this folder: copies elsewhere are made by tools like this one. Windows deletes old log files itself.
                    bool dir = n == L"sru" && r->ParentFileReferenceNumber == sys, file = n == L"srudb.dat" && r->ParentFileReferenceNumber == folder;
                    if ((dir || file) && seen.insert({ r->FileReferenceNumber, moved }).second && ++found <= 200)
                        list += L"    " + FmtTime((ULONGLONG)r->TimeStamp.QuadPart) + (dir ? L"  the folder " : L"  ") + name + (moved ? L" was renamed or moved away\n" : L" was deleted\n");
                }
            }
            off += r->RecordLength;
        }
        if (next == rd.StartUsn) break;
        rd.StartUsn = next;
    }
    DWORD end = GetLastError();
    CloseHandle(hv);
    if (!first) { c.detail = Fmt(L"The change journal could not be read (error %lu).", end); return c; }     // no records at all is not the same as no deletion
    c.status = found ? 1 : 0; c.result = found ? L"Yes" : L"No";
    c.detail = found ? list + TWEAK_NOTE + L"\n" : L"The change journal has no deleted SRUDB.dat.\n";
    c.detail += L"\nThe journal goes back to " + FmtTime(first) + L". Older deletions are not visible.";
    return c;
}

static Check JournalCheck(ULONGLONG installed) {     // a deleted journal takes the traces of other deletions with it
    Check c; c.name = L"Journal reset";
    USN_JOURNAL_DATA jd{};
    HANDLE hv = OpenJournal(jd, c);
    if (hv == INVALID_HANDLE_VALUE) { if (c.result == L"Journal is off") c.status = 1; return c; }
    CloseHandle(hv);
    ULONGLONG made = jd.UsnJournalID, boot = Now() - GetTickCount64() * 10000ULL, mb = (ULONGLONG)jd.MaximumSize >> 20;      // its id is the time it was made
    bool late = !installed || made > installed + 3 * DAY, session = late && made > boot, small = mb < 32;
    c.status = session ? 1 : (late && installed) || small ? 2 : 0;
    c.result = session ? L"Made again since the last start" : late && installed ? L"Newer than Windows" : small ? Fmt(L"Only %llu MB", mb) : L"No";
    c.detail = L"Journal made: " + FmtTime(made) + L"\nPC started: " + FmtTime(boot) + L"\nWindows installed: " + (installed ? FmtTime(installed) : L"unknown") + Fmt(L"\nMaximum size: %llu MB", mb);
    if (session || (late && installed)) c.detail += L"\n\nWindows makes the journal when it is installed. A newer one means the old one was deleted,\nand with it the traces of files that were deleted before.\nRepairing the drive (chkdsk) can also do this.";
    if (small) c.detail += L"\n\nThe usual size is 32 MB. A smaller journal forgets old changes sooner.";
    return c;
}

static Check MadeCheck(const RecordFacts& f, ULONGLONG installed) {
    Check c; c.name = L"Database missing or made again";
    WIN32_FILE_ATTRIBUTE_DATA d{}; std::wstring file = srumFolder() + L"\\SRUDB.dat";
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &d)) {
        DWORD e = GetLastError(); bool gone = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
        c.status = gone ? 1 : 2; c.result = gone ? L"Missing" : L"Could not check";
        c.detail = gone ? L"There is no " + file + L"\nEvery Windows 10 and 11 has this file." + TWEAK_NOTE : Fmt(L"The file could not be opened (error %lu).", e);
        return c;
    }
    ULONGLONG created = FtToU(d.ftCreationTime), boot = BootTime();
    bool late = installed && created > installed + 3 * DAY, session = created > boot && (!installed || created > installed + DAY / 2);
    c.status = session ? 1 : late ? 2 : 0; c.result = session ? L"Made again since the last start" : late ? L"Newer than Windows" : L"No";
    c.detail = L"File created: " + FmtTime(created) + L"\nPC started: " + FmtTime(boot) + L"\nWindows installed: " + (installed ? FmtTime(installed) : L"unknown");
    if (f.made) c.detail += L"\nDatabase made, by its header: " + FmtTime(f.made);
    if (session || late) c.detail += std::wstring(L"\n\nThe old database was deleted or replaced. Windows also makes a new one when the old one is damaged.") + TWEAK_NOTE;
    if (d.dwFileAttributes & FILE_ATTRIBUTE_READONLY) { c.status = 1; c.result = L"The file is read-only"; c.detail += L"\n\nThe database is read-only, so Windows cannot write to it. Windows never does this itself."; }
    return c;
}
static Check ServiceCheck() {
    Check c; c.name = L"Recording turned off"; DWORD start = 0, state = 0;
    bool known = RegDword(L"SYSTEM\\CurrentControlSet\\Services\\DPS", L"Start", start);
    if (SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE s = OpenServiceW(m, L"DPS", SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS st{}; if (QueryServiceStatus(s, &st)) state = st.dwCurrentState;
            CloseServiceHandle(s);
        }
        CloseServiceHandle(m);
    }
    bool off = !known || start == SERVICE_DISABLED, running = state == SERVICE_RUNNING;
    std::wstring missing;
    for (auto& p : { std::make_pair(L"{d10ca2fe-6fcf-4f6d-848e-b2e99266fa89}", L"app usage"), std::make_pair(L"{973f5d5c-1d90-4944-be8e-24b94231a174}", L"network usage") }) {
        HKEY k;
        LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, (std::wstring(EXTENSIONS) + L"\\" + p.first).c_str(), 0, KEY_READ, &k);
        if (r == ERROR_SUCCESS) RegCloseKey(k); else if (r == ERROR_FILE_NOT_FOUND) missing += std::wstring(L"    ") + p.second + L"\n";
    }
    c.status = off || !running ? 1 : missing.empty() ? 0 : 2;
    c.result = !known ? L"The service is missing" : off ? L"The service is disabled" : !running ? L"The service is not running" : missing.empty() ? L"No" : L"Parts are missing";
    c.detail = L"The Diagnostic Policy Service (DPS) writes the SRUM database.\nIts start type: " + (known ? Fmt(L"%lu (2 = automatic, 3 = manual, 4 = disabled)", start) : std::wstring(L"not found")) + (running ? L"\nIt is running." : L"\nIt is not running.");
    if (!missing.empty()) c.detail += L"\n\nThese recorders are not in the registry any more, so nothing is recorded for them:\n" + missing;
    if (c.status) c.detail += TWEAK_NOTE;
    return c;
}
static Check HistoryCheck(const RecordFacts& f, ULONGLONG installed) {
    Check c; c.name = L"Record history";
    if (!f.read) { c.status = 1; c.result = L"Database could not be read"; c.detail = f.error; return c; }
    c.detail = Fmt(L"Records: %zu\n", f.records) + L"Oldest app or network record: " + FmtTime(f.oldest) + L"\nNewest app or network record: " + FmtTime(f.newest) + L"\nOldest of any kind: " + FmtTime(f.first) + L" (energy and notification records can stay much longer)" + L"\nWindows installed: " + (installed ? FmtTime(installed) : L"unknown");
    if (!f.records) { c.status = 1; c.result = L"No records"; c.detail += TWEAK_NOTE; return c; }
    bool old = !installed || Now() > installed + 14 * DAY, brief = old && Now() < f.oldest + 7 * DAY, none = old && (!f.appUse || !f.network);
    c.status = brief || none ? 2 : 0; c.result = none ? L"A table is empty" : brief ? L"Starts late" : L"Normal";
    if (brief) c.detail += L"\n\nWindows normally keeps app and network records for 30 to 60 days. Here they only start in the last 7 days:\nthe older ones may have been deleted, or the PC was not used before that.";
    if (none) c.detail += L"\n\nThere is no record of " + std::wstring(!f.appUse ? L"app usage" : L"network usage") + L". Every PC in use has them.";
    return c;
}
static Check NewestCheck(const RecordFacts& f) {
    Check c; c.name = L"Recording stopped";
    ULONGLONG up = GetTickCount64() * 10000ULL; bool stale = f.read && up > 4 * HOUR && Now() > f.newest + 4 * HOUR;
    c.status = stale ? 2 : 0; c.result = stale ? L"No new records" : L"No";
    c.detail = L"Newest app or network record: " + FmtTime(f.newest) + L"\nPC started: " + FmtTime(BootTime());
    if (!f.read) { c.status = 2; c.result = L"Could not check"; }
    if (stale) c.detail += L"\n\nWindows writes new records about once an hour and at shutdown, but there are none from the last 4 hours.\nThe PC may have been asleep, or recording has stopped.";
    if (stale && !f.logs) c.detail += L"\nThe log files with the newest records could not be read either.";
    return c;
}
static Check ClockCheck(const RecordFacts& f) {
    Check c; c.name = L"Clock set back"; size_t n = f.jumps.size();
    bool future = f.newest > Now() + HOUR;
    c.status = n || future ? 2 : 0; c.result = n ? Fmt(L"%zu found", n) : future ? L"Records from the future" : L"No";
    for (size_t i = 0; i < n && i < 50; i++) c.detail += L"    a record from " + FmtTime(f.jumps[i].before) + L" is followed by one from " + FmtTime(f.jumps[i].after) + L"\n";
    if (n) c.detail = L"Records are numbered in the order they were written, but their times go back here:\n" + c.detail;
    if (future) c.detail += L"The newest record is from " + FmtTime(f.newest) + L", later than the clock of the PC now.\n";
    c.detail += c.status ? L"\nThe date or time of the PC was changed. Times around it can be wrong. A PC that starts\nwith a wrong clock (empty battery, another system on the PC) also causes this." : L"The times of the records are in order.";
    if (!f.read) { c.status = 2; c.result = L"Could not check"; c.detail = f.error; }
    return c;
}
static Check DamagedCheck(const RecordFacts& f) {
    Check c; c.name = L"Damaged database";
    c.status = f.damaged || !f.read ? 2 : 0; c.result = !f.read ? L"Could not be read" : f.damaged ? Fmt(L"%d damaged pages", f.damaged) : L"No";
    c.detail = !f.read ? f.error : f.damaged ? L"Some pages could not be read, so records can be missing.\nThis can happen when Windows was writing at the same time: press Refresh, then Re-run." : L"All pages with records could be read.";
    return c;
}

static std::vector<Check> RunChecks(const RecordFacts& f) {
    ULONGLONG installed = WindowsInstallTime();
    return { DeletedCheck(), JournalCheck(installed), MadeCheck(f, installed), ServiceCheck(), HistoryCheck(f, installed), NewestCheck(f), ClockCheck(f), DamagedCheck(f) };
}
