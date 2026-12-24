#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace augment {

struct Kind {
    std::string kind;
    std::string view;
};

struct Field {
    std::string name;
    uint64_t    offset = 0;
    Kind        type;
};

struct Struct {
    std::string        name;
    uint64_t           size = 0;
    std::vector<Field> fields;
};

using Rvas = std::vector<std::pair<std::string, uint64_t>>;

struct Symbols {
    Rvas                rvas;
    std::vector<Struct> structs;
};

Symbols read_dwarf(const std::string& path);

} // namespace augment
