// The contents of SRUDB.dat: programs, users and what Windows recorded about them.
#pragma once
#include "ese.hpp"

namespace srum {

struct App {
    enum Type { Program, Service, StoreApp, None };
    Type type = None;
    std::string recorded;                    // as it is in the database
    std::string name, path, service, package;    // path starts with \Device\HarddiskVolume...; service: the ones a svchost.exe runs
    uint64_t built = 0;                      // build time in the program file, FILETIME
    bool stamped = false; uint32_t checksum = 0;     // stamped: build time and checksum were recorded
};
App parseApp(int type, const std::string& text);

enum class Kind { AppUse, Network, Connection, Timeline, Period, Notification, Energy, Other };
const char* kindName(Kind k);
struct Field { std::string name; int type; };
struct Source { std::string id; Kind kind = Kind::Other; std::vector<Field> fields; int records = 0; };     // a table

struct Record {
    int source = 0, id = 0, app = 0, user = 0;       // app and user: index into the lists of Data, 0 is "none"
    uint64_t written = 0;                    // when Windows saved it
    uint64_t time = 0;                       // when it happened, as exact as it is known
    uint32_t values = 0;                     // first of its values in Data::pool
};
const int64_t NOTHING = INT64_MIN;           // a value that is not there

struct Data {
    ese::Header header;
    std::vector<App> apps;
    std::vector<std::string> users;          // SIDs
    std::vector<Source> sources;
    std::vector<Record> records;
    std::vector<int64_t> pool;               // values; for text and binary the index in texts
    std::vector<std::string> texts;
    int damaged = 0;
    int64_t get(const Record& r, const char* field) const;      // NOTHING if there is none
};
bool read(Bytes file, Data& out, std::string& error);

struct Program {                             // all records of one program
    int app = 0, count[8] = {};
    std::vector<int> users;                  // without the ids of single logons
    uint64_t first = 0, last = 0;
    uint64_t sent = 0, received = 0, active = 0, focus = 0, input = 0, bytesRead = 0, bytesWritten = 0, cycles = 0;       // active: 100 ns; focus and input: seconds
};
std::vector<Program> programs(const Data& d);

struct ClockJump { uint64_t before = 0, after = 0; };
std::vector<ClockJump> clockJumps(const Data& d);      // the clock of the PC was set back: a later record has an earlier time

std::string sidText(View v);
inline bool isLogonSid(const std::string& s) { return s.compare(0, 8, "S-1-5-5-") == 0; }

}
