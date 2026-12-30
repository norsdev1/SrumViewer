// Reads an ESE database (the format of SRUDB.dat) from memory, also when it was copied while it was in use.
#pragma once
#include "bytes.hpp"
#include <functional>
#include <map>

namespace ese {
using srum::Bytes; using srum::View;

enum Type { Bit = 1, UByte, Short, Long, Currency, Single, Double, DateTime, Binary, Text, LongBinary, LongText, ULong = 14, LongLong, GuidType, UShort, ULongLong };

struct Column { int id = 0, type = 0, size = 0; std::string name; size_t at = 0; };      // at: place in a record, for columns of a fixed size
struct Table {
    std::string name;
    uint32_t object = 0, page = 0, longPage = 0;             // first page of its records, and of its long values
    std::vector<Column> columns;
    const Column* column(const std::string& name) const;
};
struct Value {
    bool null = true;
    int64_t num = 0;                                         // numbers; the bits of a Double or DateTime
    Bytes data;                                              // text, binary and GUID
};
struct Header { uint64_t created = 0; int state = 0; uint32_t pageSize = 0; };       // created: FILETIME

class Database {
public:
    bool open(Bytes file, std::string& error);
    const Header& header() const { return header_; }
    const std::vector<Table>& tables() const { return tables_; }
    int damagedPages() const { return damaged_; }
    void records(const Table& t, const std::function<void(View)>& each);
    Value value(const Table& t, const Column& c, View record);

private:
    struct Node { Bytes key; View data; };
    View page(uint32_t number) const;
    std::vector<Node> nodes(View page) const;
    void walk(uint32_t number, uint32_t object, std::vector<bool>& seen, const std::function<void(const Node&)>& each);
    Bytes longValue(const Table& t, View id);
    bool readCatalog(uint32_t first);

    Bytes file_;
    Header header_;
    size_t headSize_ = 40;
    std::vector<Table> tables_;
    std::map<uint32_t, std::map<Bytes, Bytes>> longValues_;    // by the table's long value page
    int damaged_ = 0;
};

Bytes unpack(View v);                                        // a compressed value; empty if the method is not known

}
