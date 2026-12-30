// Windows side: reading this PC's SRUM database or copied files, checks of the files on disk.
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <map>
#include <string>
#include <vector>
#include "../core/srum.hpp"

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);
inline std::wstring Lower(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }
inline std::wstring DirOf(const std::wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? L"" : p.substr(0, i); }

// acquire.cpp
struct Loaded {
    srum::Data data;
    std::vector<std::wstring> users;                        // names, in the order of data.users
    std::map<int64_t, std::wstring> networks;               // Wi-Fi names by profile number
    std::vector<std::wstring> notes;
    std::wstring error;
    bool logs = false;                                      // the newest records were added from the log files
};
Loaded loadPC();
Loaded loadPath(const std::wstring& path);                  // SRUDB.dat, a folder with it, or a .zip
std::wstring srumFolder();
std::map<std::wstring, std::wstring> driveNumbers();        // \device\harddiskvolume3 to C:, as it is now
std::wstring drivePath(const std::map<std::wstring, std::wstring>& drives, const std::wstring& device);     // unchanged if no drive has that number

// verify.cpp
enum class State { None, Checking, OnDisk, NotOnDisk, NoDrive, Network };     // None: no path is known, or a database of another PC
struct FileCheck {
    std::wstring path;                                      // where it was found
    State state = State::None;
    uint64_t lastModified = 0, size = 0, built = 0;         // FILETIME; built: from the file itself
    uint32_t checksum = 0;
    bool program = false;                                   // built and checksum were read
    std::string signature, signer;                          // signature: Signed, Unsigned, Invalid, No access or empty
};
FileCheck checkFile(const std::wstring& path);              // from drivePath
bool readStamp(const std::wstring& path, FileCheck& fc);    // only built and checksum
bool sameBuild(const srum::App& a, const FileCheck& f);     // is this the file that was recorded?
std::string fileSha256(const std::wstring& path);           // "" if it cannot be read
