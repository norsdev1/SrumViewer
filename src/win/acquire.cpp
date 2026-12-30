#include "win.hpp"
#include "../core/hive.hpp"
#include <sddl.h>
#include <winioctl.h>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <malloc.h>
#include <memory>
using srum::Bytes;

std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}
static bool ends(const std::wstring& s, const wchar_t* e) { size_t n = wcslen(e); return s.size() >= n && s.compare(s.size() - n, n, e) == 0; }
static std::wstring leaf(const std::wstring& p) { return p.substr(p.find_last_of(L"\\/") + 1); }
// Calls each(path, file) for the files under dir. Links are not followed.
template <class F> static void walk(const std::wstring& dir, int depth, F&& each) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName, p = dir + L"\\" + n;
        if (n == L"." || n == L"..") continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) each(p, fd);
        else if (depth > 0 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(p, depth - 1, each);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// ------------------------------------------------------------ files that are in use
static std::string lastError() {
    wchar_t buf[512] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, GetLastError(), 0, buf, 511, nullptr);
    std::string s = narrow(buf);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.')) s.pop_back();
    return s;
}

static bool readShared(const std::wstring& path, Bytes& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart < (1LL << 31);
    if (ok) {
        out.resize(size_t(size.QuadPart));
        size_t got = 0;
        while (ok && got < out.size()) {
            DWORD n = 0;
            ok = ReadFile(h, out.data() + got, DWORD(std::min<size_t>(out.size() - got, 1 << 24)), &n, nullptr) && n;
            got += n;
        }
    }
    CloseHandle(h);
    return ok;
}

// A file held open by the system (SRUDB.dat) can still be opened for its attributes, which is enough to ask
// NTFS where its clusters are; those are then read from the volume.
static bool readRaw(const std::wstring& path, Bytes& out, std::string& err) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = lastError(); return false; }
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(h, &size) || size.QuadPart >= (1LL << 31)) { err = "file size not available"; CloseHandle(h); return false; }
    struct Run { LONGLONG vcn, count, lcn; };
    std::vector<Run> runs;
    STARTING_VCN_INPUT_BUFFER in = {};
    std::vector<uint8_t> buf(64 * 1024);
    for (;;) {
        DWORD ret = 0;
        BOOL ok = DeviceIoControl(h, FSCTL_GET_RETRIEVAL_POINTERS, &in, sizeof in, buf.data(), DWORD(buf.size()), &ret, nullptr);
        DWORD e = ok ? 0 : GetLastError();
        if (!ok && e != ERROR_MORE_DATA) {
            if (e == ERROR_HANDLE_EOF) break;
            err = "cluster map not available (" + lastError() + ")";
            CloseHandle(h);
            return false;
        }
        auto* rp = reinterpret_cast<RETRIEVAL_POINTERS_BUFFER*>(buf.data());
        LONGLONG vcn = rp->StartingVcn.QuadPart;
        for (DWORD i = 0; i < rp->ExtentCount; i++) {
            runs.push_back({vcn, rp->Extents[i].NextVcn.QuadPart - vcn, rp->Extents[i].Lcn.QuadPart});
            vcn = rp->Extents[i].NextVcn.QuadPart;
        }
        if (ok || rp->ExtentCount == 0) break;
        in.StartingVcn.QuadPart = vcn;
    }
    CloseHandle(h);
    if (runs.empty() && size.QuadPart) { err = "file has no clusters of its own"; return false; }   // tiny files live inside the MFT

    wchar_t mount[MAX_PATH], volName[MAX_PATH];
    if (!GetVolumePathNameW(path.c_str(), mount, MAX_PATH) || !GetVolumeNameForVolumeMountPointW(mount, volName, MAX_PATH)) {
        err = "volume not found (" + lastError() + ")";
        return false;
    }
    DWORD spc, bps, fc, tc;
    if (!GetDiskFreeSpaceW(mount, &spc, &bps, &fc, &tc)) { err = lastError(); return false; }
    const LONGLONG cluster = LONGLONG(spc) * bps;
    std::wstring dev = volName;
    if (!dev.empty() && dev.back() == L'\\') dev.pop_back();      // \\?\Volume{...}
    HANDLE vol = CreateFileW(dev.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (vol == INVALID_HANDLE_VALUE) { err = "volume could not be opened (" + lastError() + ")"; return false; }

    out.assign(size_t(size.QuadPart), 0);
    const size_t chunk = 4 << 20;
    std::unique_ptr<uint8_t, decltype(&_aligned_free)> tmp((uint8_t*)_aligned_malloc(chunk, 4096), &_aligned_free);
    bool ok = tmp != nullptr;
    if (!ok) err = "out of memory";
    for (auto& r : runs) {
        if (r.lcn < 0) continue;                                     // sparse: zeros
        for (LONGLONG done = 0; ok && done < r.count * cluster;) {
            LONGLONG fileOff = r.vcn * cluster + done;
            if (fileOff >= size.QuadPart) break;
            DWORD want = DWORD(std::min<LONGLONG>(chunk, r.count * cluster - done));
            LARGE_INTEGER pos;
            pos.QuadPart = r.lcn * cluster + done;
            DWORD got = 0;
            ok = SetFilePointerEx(vol, pos, nullptr, FILE_BEGIN) && ReadFile(vol, tmp.get(), want, &got, nullptr) && got == want;
            if (!ok) { err = "volume read failed (" + lastError() + ")"; break; }
            size_t copy = size_t(std::min<LONGLONG>(want, size.QuadPart - fileOff));
            memcpy(out.data() + fileOff, tmp.get(), copy);
            done += want;
        }
        if (!ok) break;
    }
    CloseHandle(vol);
    return ok;
}

static bool readAny(const std::wstring& path, Bytes& out, std::string& err) {
    if (readShared(path, out)) return true;
    err = lastError();
    std::string e;
    if (readRaw(path, out, e)) return true;
    err += "; " + e;
    return false;
}

// ------------------------------------------------------------ registry of this PC, or a copied SOFTWARE file
struct Registry {                                            // paths are below HKLM\SOFTWARE
    std::function<std::vector<std::wstring>(const std::wstring&)> keys;
    std::function<Bytes(const std::wstring&, const wchar_t*)> value;
};
static Registry pcRegistry() {
    const std::wstring top = L"SOFTWARE\\";
    return { [top](const std::wstring& key) {
                 std::vector<std::wstring> out; HKEY k;
                 if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (top + key).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return out;
                 wchar_t n[256]; DWORD len = 256;
                 for (DWORD i = 0; RegEnumKeyExW(k, i, n, &len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; i++, len = 256) out.push_back(n);
                 RegCloseKey(k);
                 return out;
             },
             [top](const std::wstring& key, const wchar_t* name) {
                 Bytes b(8192); DWORD size = (DWORD)b.size();
                 if (RegGetValueW(HKEY_LOCAL_MACHINE, (top + key).c_str(), name, RRF_RT_ANY | RRF_NOEXPAND, nullptr, b.data(), &size) != ERROR_SUCCESS) size = 0;
                 b.resize(size);
                 return b;
             } };
}
static Registry fileRegistry(std::shared_ptr<srum::Hive> h) {
    return { [h](const std::wstring& key) {
                 std::vector<std::wstring> out;
                 if (uint32_t at = h->find(narrow(key))) for (uint32_t s : h->subkeys(at)) out.push_back(widen(h->name(s)));
                 return out;
             },
             [h](const std::wstring& key, const wchar_t* name) {
                 uint32_t at = h->find(narrow(key));
                 return at ? h->value(at, narrow(name)) : Bytes();
             } };
}
// Windows keeps the name of a Wi-Fi network in its "channel hints": the length, then the name.
static void readNetworks(const Registry& r, Loaded& out) {
    const std::wstring top = L"Microsoft\\WlanSvc\\Interfaces";
    for (auto& card : r.keys(top)) for (auto& p : r.keys(top + L"\\" + card + L"\\Profiles")) {
        std::wstring key = top + L"\\" + card + L"\\Profiles\\" + p;
        Bytes index = r.value(key, L"ProfileIndex"), hints = r.value(key + L"\\MetaData", L"Channel Hints");
        srum::View h(hints);
        if (index.size() < 4 || !h.u32(0) || h.u32(0) > 32 || !h.has(4, h.u32(0))) continue;
        out.networks[srum::View(index).u32(0)] = widen(std::string((const char*)h.p + 4, h.u32(0)));
    }
}
static void nameUsers(const Registry* r, bool here, Loaded& out) {
    for (auto& s : out.data.users) {
        std::wstring sid = widen(s), name;
        if (srum::isLogonSid(s)) name = L"Logon session";
        else if (s == "S-1-5-18") name = L"SYSTEM"; else if (s == "S-1-5-19") name = L"LOCAL SERVICE"; else if (s == "S-1-5-20") name = L"NETWORK SERVICE";
        else if (s.compare(0, 9, "S-1-5-90-") == 0) name = L"Window Manager"; else if (s.compare(0, 9, "S-1-5-96-") == 0) name = L"Font Driver Host";
        else if (s.compare(0, 9, "S-1-5-21-") == 0) {
            if (r) {
                Bytes b = r->value(L"Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\" + sid, L"ProfileImagePath");
                name = leaf(widen(srum::utf16z(b, 0)));
            }
            PSID p = nullptr;
            if (name.empty() && here && ConvertStringSidToSidW(sid.c_str(), &p)) {
                wchar_t n[256], d[256]; DWORD a = 256, c = 256; SID_NAME_USE use;
                if (LookupAccountSidW(nullptr, p, n, &a, d, &c, &use)) name = n;
                LocalFree(p);
            }
        }
        out.users.push_back(name.empty() ? sid : name);
    }
}

std::map<std::wstring, std::wstring> driveNumbers() {
    std::map<std::wstring, std::wstring> m;
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        wchar_t name[] = { c, L':', 0 }, target[512];
        if (QueryDosDeviceW(name, target, 512)) m.emplace(Lower(target), name);
    }
    return m;
}
std::wstring drivePath(const std::map<std::wstring, std::wstring>& drives, const std::wstring& device) {
    const std::wstring l = Lower(device);
    if (l.compare(0, 12, L"\\device\\mup\\") == 0) return L"\\\\" + device.substr(12);
    size_t rest = l.compare(0, 8, L"\\device\\") == 0 ? l.find(L'\\', 8) : std::wstring::npos;
    if (rest == std::wstring::npos) return device;
    auto d = drives.find(l.substr(0, rest));
    return d == drives.end() ? device : d->second + device.substr(rest);
}

// ------------------------------------------------------------ loading
struct TempFolder {
    std::wstring path;
    TempFolder() {
        wchar_t t[MAX_PATH] = L""; GetTempPathW(MAX_PATH, t);
        static int n = 0;
        path = std::wstring(t) + L"SrumViewer-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++n);
        if (!CreateDirectoryW(path.c_str(), nullptr)) path.clear();
    }
    ~TempFolder() { std::error_code ec; if (!path.empty()) std::filesystem::remove_all(path, ec); }
};
static bool writeFile(const std::wstring& path, const Bytes& b) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0; bool ok = WriteFile(h, b.data(), (DWORD)b.size(), &n, nullptr) && n == b.size();
    CloseHandle(h);
    return ok;
}
// Windows writes new records to log files first. Its own tool (esentutl) adds them to a copy of the database in a temporary
// folder; the original is never touched: /d says that the database is in the current folder.
static bool addLogs(const std::wstring& folder, const Bytes& database, Bytes& out) {
    std::vector<std::pair<std::wstring, Bytes>> logs; std::string err;
    walk(folder, 0, [&](const std::wstring& p, const WIN32_FIND_DATAW&) {
        std::wstring n = Lower(leaf(p)); Bytes b;
        if (n.compare(0, 3, L"sru") == 0 && ends(n, L".log") && n != L"srutmp.log" && readAny(p, b, err)) logs.push_back({ leaf(p), std::move(b) });
    });
    if (logs.empty()) return false;
    TempFolder t;
    if (t.path.empty() || !writeFile(t.path + L"\\SRUDB.dat", database)) return false;
    for (auto& l : logs) if (!writeFile(t.path + L"\\" + l.first, l.second)) return false;
    wchar_t sys[MAX_PATH] = L""; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = std::wstring(sys) + L"\\esentutl.exe", cmd = L"\"" + exe + L"\" /r SRU /i /d /o";
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, t.path.c_str(), &si, &pi)) return false;
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return code == 0 && readShared(t.path + L"\\SRUDB.dat", out);
}
static bool readDatabase(const std::wstring& file, Loaded& l) {
    Bytes b, fresh; std::string err;
    if (!readAny(file, b, err)) { l.error = L"SRUDB.dat could not be read: " + widen(err); return false; }
    srum::Data with;
    std::string bad;
    bool ok = srum::read(b, l.data, err);
    bool closed = ok && l.data.header.state == 3;                           // everything is already in the database
    if (!closed && addLogs(DirOf(file), b, fresh) && srum::read(std::move(fresh), with, bad) && with.records.size() >= l.data.records.size()) {
        if (ok) with.header = l.data.header;
        l.data = std::move(with); l.logs = ok = true;
    }
    if (!ok) { l.error = widen(err); return false; }
    if (!closed && !l.logs) l.notes.push_back(L"The newest records can be missing: the log files could not be added");
    if (l.data.damaged) l.notes.push_back(std::to_wstring(l.data.damaged) + L" damaged pages in the database");
    return true;
}
std::wstring srumFolder() { wchar_t s[MAX_PATH] = L"C:\\Windows\\System32"; GetSystemDirectoryW(s, MAX_PATH); return std::wstring(s) + L"\\sru"; }
Loaded loadPC() {
    Loaded l; std::wstring file = srumFolder() + L"\\SRUDB.dat";
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() != ERROR_ACCESS_DENIED) { l.error = L"This PC has no SRUM database. SRUM Bypass shows why."; return l; }
    if (!readDatabase(file, l)) return l;
    Registry r = pcRegistry();
    readNetworks(r, l); nameUsers(&r, true, l);
    return l;
}
static bool unpack(const std::wstring& zip, const std::wstring& to, std::wstring& err) {     // tar.exe is part of Windows 10 and 11
    wchar_t sys[MAX_PATH] = L""; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = std::wstring(sys) + L"\\tar.exe", cmd = L"\"" + exe + L"\" -xf \"" + zip + L"\" -C \"" + to + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) { err = L"The .zip could not be opened (error " + std::to_wstring(GetLastError()) + L")"; return false; }
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;      // a damaged .zip can still give some files; an empty result is reported by the caller
}
Loaded loadPath(const std::wstring& given) {
    const std::wstring path = std::filesystem::absolute(given).wstring();
    Loaded l; TempFolder temp;
    DWORD at = GetFileAttributesW(path.c_str());
    if (at == INVALID_FILE_ATTRIBUTES) { l.error = L"Not found: " + path; return l; }
    std::wstring root = path, database, software;
    if (ends(Lower(path), L".zip")) {
        if (temp.path.empty() || !unpack(path, temp.path, l.error)) { if (l.error.empty()) l.error = L"The .zip could not be unpacked"; return l; }
        root = temp.path; at = FILE_ATTRIBUTE_DIRECTORY;
    }
    if (at & FILE_ATTRIBUTE_DIRECTORY) {
        int found = 0;
        walk(root, 24, [&](const std::wstring& p, const WIN32_FIND_DATAW&) {
            std::wstring n = Lower(leaf(p));
            if (n == L"srudb.dat" && !found++) database = p;
            if (n == L"software" && software.empty()) software = p;
        });
        if (!found) { l.error = L"No SRUDB.dat was found there."; return l; }
        if (found > 1) l.notes.push_back(std::to_wstring(found) + L" databases found, this is the first one");
    } else {
        database = path;
        for (const wchar_t* s : { L"\\SOFTWARE", L"\\..\\config\\SOFTWARE" }) if (software.empty() && GetFileAttributesW((DirOf(path) + s).c_str()) != INVALID_FILE_ATTRIBUTES) software = DirOf(path) + s;
    }
    if (!readDatabase(database, l)) return l;
    auto hive = std::make_shared<srum::Hive>(); Bytes b; std::string err;
    Registry r;
    bool named = !software.empty() && readAny(software, b, err) && hive->load(std::move(b));
    if (named) { r = fileRegistry(hive); readNetworks(r, l); }
    nameUsers(named ? &r : nullptr, false, l);
    return l;
}
