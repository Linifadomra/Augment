// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace augment::dwarf {

struct TypeKind {
    std::string kind;
    std::string view;
};

std::string attr_value(std::string_view raw);
std::optional<uint64_t> parse_addr(std::string_view raw);
std::optional<uint64_t> parse_byte_size(std::string_view raw);
std::optional<uint64_t> parse_member_location(std::string_view raw);
TypeKind type_kind(std::string_view type_name);
bool is_anonymous_type(std::string_view name);

} // namespace augment::dwarf
