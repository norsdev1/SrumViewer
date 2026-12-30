// Reads keys and values of a copied registry file (regf). Only used for the names of users and Wi-Fi networks.
#pragma once
#include "bytes.hpp"

namespace srum {

class Hive {
public:
    bool load(Bytes file);
    uint32_t find(const std::string& path) const;            // the place of a key, 0 if it is missing
    std::vector<uint32_t> subkeys(uint32_t key) const;
    std::string name(uint32_t key) const;
    Bytes value(uint32_t key, const std::string& name) const;     // empty if it is missing

private:
    View cell(uint32_t at) const;
    void list(uint32_t at, int depth, std::vector<uint32_t>& out) const;
    Bytes file_;
};

}
