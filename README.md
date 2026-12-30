# SrumViewer

**English** · [Türkçe](README.tr.md)

SrumViewer reads SRUM (System Resource Usage Monitor), the database in which Windows notes about once an hour which programs were active, for how long, and how much they sent and received. It shows the last 24 hours, also programs that were deleted since then. It is made for manual PC checks in FiveM and other games.

made by Nors

## Use
Download `SrumViewer.exe` from [Releases](../../releases) and run it. Windows asks for administrator rights, because the database is locked while Windows is running. It needs Windows 10 or 11, 64-bit, and nothing else. It never changes the database: it works on a copy in the temporary folder, which is deleted right after.

**The last hour can be missing.** Windows keeps new records in memory and saves them about once an hour and at shutdown. The bottom line shows the newest record.

## Two views
Both show only the last 24 hours. For copied files, that is the 24 hours before the newest record. The bypass checks look at the whole database.

- **Programs**: one row for each program, with everything Windows recorded about it added up.
- **Records**: every single record, in the order of time, with what was sent and received in each hour. Energy records are hidden until you turn on **Other**. Right-click a program and choose **Show only its records** to see its history.

| Column | What it shows |
|---|---|
| Last Seen | The newest record of the program. Windows saves about once an hour, so the program was used in the hour before this time |
| User | The accounts that used it |
| Status | On disk, Not on disk, No drive (the drive is not connected now), Network (not checked) or Name only |
| Signature | The digital signature of the file on disk |
| Sent / Received | Network traffic of the program |
| Active Time | How long it was active, as Windows counts it. Several copies at the same time add up |

**Name only**: Windows saves some records without a path, only with the name, build time and checksum of the program. SrumViewer compares these with the programs on the PC. If a file is the same, its path is shown and the two entries become one. If not, the program can be deleted, updated or somewhere else.

**Details** (press Enter or right-click a row; double-click opens the folder of the file): first and last time, time in focus, keyboard and mouse use, disk use, other files with the same name, and the newest records.

## Records
| Type | What Windows recorded |
|---|---|
| App usage | Active time, CPU and disk use of a program in about one hour |
| Network | What it sent and received, and over which network (with the Wi-Fi name) |
| Connections | When the PC was connected, and for how long |
| Timeline | Runs of a program, to the minute, with time in focus. Usually only the last days are kept |
| Other | Usage periods, notifications, energy and battery |

Windows usually keeps app and network records for 30 to 60 days. Energy and notification records can stay much longer.

## Filters
**Not on disk**, **On disk**, **Since logon** and **Used network** combine: a row must match all that are on. In Records, the type filters are "one of them". The search box looks in names, paths, signers, users and network names.

## SRUM Bypass
The **SRUM Bypass** button looks for signs that SRUM was deleted, replaced or kept from recording:

| Check | Looks at |
|---|---|
| Database deleted | A deleted or renamed `SRUDB.dat` or its folder in the change journal. The details show how far back the journal goes |
| Journal reset | Was the change journal deleted and made again, or made smaller? |
| Database missing or made again | A database that is missing, read-only, or newer than Windows |
| Recording turned off | The Diagnostic Policy Service (DPS), which writes the database, and the recorders in the registry |
| Record history | Few days of records, or an empty table |
| Recording stopped | No new record in the last 4 hours while the PC was on |
| Clock set back | Records whose times go back: the clock of the PC was changed |
| Damaged database | Pages that could not be read |

FAIL is a clear sign, WARN means "look closer". Cleaning and tweak programs also cause some of these, so none of them is proof by itself.

## Controls
- Click a column header to sort, drag the line between two headers to resize a column.
- Right-click an entry to show or copy its details, to show only its records, or to open its folder or properties. **View on VirusTotal** opens the page of the file's SHA256 in the browser; the file itself is not uploaded.
- Drop a `SRUDB.dat`, a folder or a `.zip` on the window to read copied files. `SrumViewer.exe <path>` does the same. With the `SRU*.log` files and the `SOFTWARE` registry file next to it, the newest records, users and Wi-Fi names are shown too. **Back to this PC** returns. Copied files are not compared with this PC's disk.
- Keys: F5 refresh · Ctrl+F search · Ctrl+C copy the details · Enter details · arrows, PgUp, PgDn, Home, End move · Esc close.

If it ever stops unexpectedly, it writes `SrumViewer-error.txt` next to the exe.

## Build
It uses no third-party libraries, only Windows itself. With MinGW-w64, run `build.bat` (Windows) or `./build_mingw.sh` (Linux).

- `src/core`: the database format, the SRUM records and the registry file reader. `tests/selftest.cpp` checks the first two.
- `src/win`: reading the locked database, files on disk and signatures, the bypass checks and the window.
