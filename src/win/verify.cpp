#include "win.hpp"
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <mscat.h>
#include <cstdio>

static std::string signerName(HANDLE state) {
    CRYPT_PROVIDER_DATA* pd = WTHelperProvDataFromStateData(state);
    if (!pd) return "";
    CRYPT_PROVIDER_SGNR* sg = WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0);
    if (!sg) return "";
    CRYPT_PROVIDER_CERT* pc = WTHelperGetProvCertFromChain(sg, 0);
    if (!pc || !pc->pCert) return "";
    wchar_t name[256] = {};
    CertGetNameStringW(pc->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256);
    return narrow(name);
}

// Runs WinVerifyTrust on prepared data; returns the trust result and fills the signer on success.
static LONG verify(WINTRUST_DATA& wd, std::string& signer) {
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    wd.cbStruct = sizeof wd;
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
    LONG r = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &wd);
    if (r == ERROR_SUCCESS || r == CERT_E_EXPIRED) signer = signerName(wd.hWVTStateData);
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &wd);
    return r;
}

// The SHA256-capable catalog functions are looked up at run time: not every import library has them.
using AcquireFn = BOOL(WINAPI*)(HCATADMIN*, const GUID*, PCWSTR, PCCERT_STRONG_SIGN_PARA, DWORD);
using HashFn = BOOL(WINAPI*)(HCATADMIN, HANDLE, DWORD*, BYTE*, DWORD);

static bool catalogSigned(const std::wstring& path, HANDLE file, std::string& signer) {
    static const GUID driverAction = DRIVER_ACTION_VERIFY;
    static HMODULE wt = LoadLibraryW(L"wintrust.dll");
    static auto acquire2 = (AcquireFn)(void*)GetProcAddress(wt, "CryptCATAdminAcquireContext2");
    static auto hash2 = (HashFn)(void*)GetProcAddress(wt, "CryptCATAdminCalcHashFromFileHandle2");
    if (!acquire2 || !hash2) return false;
    HCATADMIN admin = nullptr;
    // SHA256 catalogs first (Windows 10/11), then SHA1 ones
    for (const wchar_t* alg : {L"SHA256", (const wchar_t*)nullptr}) {
        if (!acquire2(&admin, &driverAction, alg, nullptr, 0)) continue;
        BYTE hash[64];
        DWORD hashLen = sizeof hash;
        SetFilePointer(file, 0, nullptr, FILE_BEGIN);
        bool found = false;
        if (hash2(admin, file, &hashLen, hash, 0)) {
            HCATINFO cat = CryptCATAdminEnumCatalogFromHash(admin, hash, hashLen, 0, nullptr);
            if (cat) {
                CATALOG_INFO ci = {};
                ci.cbStruct = sizeof ci;
                if (CryptCATCatalogInfoFromContext(cat, &ci, 0)) {
                    wchar_t tag[129] = {};
                    for (DWORD i = 0; i < hashLen && i < 64; i++) swprintf(tag + i * 2, 3, L"%02X", hash[i]);
                    WINTRUST_CATALOG_INFO wc = {};
                    wc.cbStruct = sizeof wc;
                    wc.pcwszCatalogFilePath = ci.wszCatalogFile;
                    wc.pcwszMemberFilePath = path.c_str();
                    wc.pcwszMemberTag = tag;
                    wc.hMemberFile = file;
                    wc.pbCalculatedFileHash = hash;
                    wc.cbCalculatedFileHash = hashLen;
                    wc.hCatAdmin = admin;
                    WINTRUST_DATA wd = {};
                    wd.dwUnionChoice = WTD_CHOICE_CATALOG;
                    wd.pCatalog = &wc;
                    found = verify(wd, signer) == ERROR_SUCCESS;
                }
                CryptCATAdminReleaseCatalogContext(admin, cat, 0);
            }
        }
        CryptCATAdminReleaseContext(admin, 0);
        if (found) return true;
    }
    return false;
}

std::string fileSha256(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return "";
    HCRYPTPROV prov = 0;
    HCRYPTHASH hash = 0;
    std::string out;
    if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) && CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash)) {
        std::vector<BYTE> buf(1 << 20);
        DWORD got = 0, n = 32;
        BYTE h[32];
        bool ok;
        while ((ok = ReadFile(file, buf.data(), DWORD(buf.size()), &got, nullptr)) && got) if (!CryptHashData(hash, buf.data(), got, 0)) { ok = false; break; }
        if (ok && CryptGetHashParam(hash, HP_HASHVAL, h, &n, 0))
            for (BYTE b : h) { char t[3]; snprintf(t, sizeof t, "%02x", b); out += t; }
    }
    if (hash) CryptDestroyHash(hash);
    if (prov) CryptReleaseContext(prov, 0);
    CloseHandle(file);
    return out;
}

bool readStamp(const std::wstring& path, FileCheck& fc) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BYTE dos[64] = {}, pe[92] = {}; DWORD got = 0; LONG at = 0;
    if (ReadFile(file, dos, 64, &got, nullptr) && got == 64 && dos[0] == 'M' && dos[1] == 'Z') {
        memcpy(&at, dos + 60, 4);
        fc.program = at > 0 && SetFilePointer(file, at, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER && ReadFile(file, pe, sizeof pe, &got, nullptr) && got == sizeof pe && !memcmp(pe, "PE\0", 4);
    }
    CloseHandle(file);
    if (!fc.program) return false;
    DWORD built; memcpy(&built, pe + 8, 4); memcpy(&fc.checksum, pe + 88, 4);
    fc.built = (built + 11644473600ULL) * 10000000ULL;
    return true;
}
bool sameBuild(const srum::App& a, const FileCheck& f) {
    if (!a.stamped || !f.program || a.checksum != f.checksum) return false;
    uint64_t diff = a.built > f.built ? a.built - f.built : f.built - a.built;
    const uint64_t quarter = 9000000000ULL;                                                 // could be written in local time: allow whole quarters of an hour
    return diff <= 56 * quarter && diff % quarter == 0;
}

FileCheck checkFile(const std::wstring& given) {
    FileCheck fc; fc.path = given;
    if (_wcsnicmp(given.c_str(), L"\\Device\\", 8) == 0) {                                          // the number of a drive can change: look on all fixed drives
        fc.state = State::NoDrive;
        size_t rest = given.find(L'\\', 8);
        if (rest == std::wstring::npos || _wcsnicmp(given.c_str() + 8, L"HarddiskVolume", 14) != 0) return fc;
        DWORD drives = GetLogicalDrives();
        for (int i = 0; i < 26; i++) {
            std::wstring root = std::wstring(1, wchar_t(L'A' + i)) + L":", p = root + given.substr(rest);
            if (!(drives >> i & 1) || GetDriveTypeW((root + L"\\").c_str()) != DRIVE_FIXED || GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            fc.path = p; break;
        }
        if (fc.path == given) return fc;
    }
    std::wstring path = fc.path;
    if (path.compare(0, 2, L"\\\\") == 0) { fc.state = State::Network; return fc; }     // never connect to another PC
    if (path.size() < 4 || path[1] != L':' || path[2] != L'\\') { fc.state = State::None; return fc; }
    const wchar_t root[] = { path[0], L':', L'\\', 0 };
    if (GetDriveTypeW(root) == DRIVE_REMOTE) { fc.state = State::Network; return fc; }
    if (path.size() >= MAX_PATH) path = L"\\\\?\\" + path;
    WIN32_FILE_ATTRIBUTE_DATA ad = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &ad)) {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) { fc.state = State::OnDisk; fc.signature = "No access"; return fc; }
        fc.state = GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, nullptr, 0) ? State::NotOnDisk : State::NoDrive;
        return fc;
    }
    fc.state = State::OnDisk;
    fc.lastModified = uint64_t(ad.ftLastWriteTime.dwHighDateTime) << 32 | ad.ftLastWriteTime.dwLowDateTime;
    if (ad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return fc;
    fc.size = uint64_t(ad.nFileSizeHigh) << 32 | ad.nFileSizeLow;
    if (ad.dwFileAttributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) { fc.signature = "No access"; return fc; }     // only in the cloud: reading it would download it
    readStamp(path, fc);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) { fc.signature = "No access"; return fc; }
    WINTRUST_FILE_INFO fi = {};
    fi.cbStruct = sizeof fi;
    fi.pcwszFilePath = path.c_str();
    fi.hFile = file;
    WINTRUST_DATA wd = {};
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    LONG r = verify(wd, fc.signer);
    if (r == ERROR_SUCCESS) fc.signature = "Signed";
    else if (r == TRUST_E_NOSIGNATURE || r == TRUST_E_SUBJECT_FORM_UNKNOWN || r == TRUST_E_PROVIDER_UNKNOWN)
        fc.signature = catalogSigned(path, file, fc.signer) ? "Signed" : "Unsigned";
    else fc.signature = "Invalid";
    CloseHandle(file);
    return fc;
}
