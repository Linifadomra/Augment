// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#include "text_rules.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <utility>

namespace augment::dwarf {
namespace {

constexpr std::string_view kSpace = " \t\n\r\f\v";

constexpr std::array<std::pair<std::string_view, std::string_view>, 25> kPrimitives{{
    {"void", "void"},     {"bool", "u8"},          {"_Bool", "u8"},
    {"char", "i8"},       {"signed char", "i8"},   {"unsigned char", "u8"},
    {"u8", "u8"},         {"s8", "i8"},            {"u16", "u16"},
    {"s16", "i16"},       {"u32", "u32"},          {"s32", "i32"},
    {"int", "i32"},       {"unsigned int", "u32"}, {"unsigned", "u32"},
    {"long", "i32"},      {"unsigned long", "u32"}, {"long long", "i64"},
    {"unsigned long long", "u64"}, {"f32", "f32"}, {"float", "f32"},
    {"f64", "f64"},       {"double", "f64"},       {"size_t", "u64"},
    {"ptrdiff_t", "i64"},
}};

bool is_hex(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }
bool is_digit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
bool is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

std::string_view strip(std::string_view s) {
    const size_t first = s.find_first_not_of(kSpace);
    if (first == std::string_view::npos) return {};
    return s.substr(first, s.find_last_not_of(kSpace) - first + 1);
}

std::optional<uint64_t> first_hex(std::string_view raw) {
    for (size_t at = raw.find("0x"); at != std::string_view::npos; at = raw.find("0x", at + 1)) {
        size_t end = at + 2;
        while (end < raw.size() && is_hex(raw[end])) ++end;
        if (end > at + 2)
            return std::strtoull(std::string(raw.substr(at + 2, end - at - 2)).c_str(), nullptr, 16);
    }
    return std::nullopt;
}

std::optional<uint64_t> first_decimal(std::string_view raw) {
    size_t at = 0;
    while (at < raw.size()) {
        if (!is_digit(raw[at])) { ++at; continue; }
        size_t end = at;
        while (end < raw.size() && is_digit(raw[end])) ++end;
        const bool starts_word = at == 0 || !is_word(raw[at - 1]);
        const bool ends_word   = end == raw.size() || !is_word(raw[end]);
        if (starts_word && ends_word)
            return std::strtoull(std::string(raw.substr(at, end - at)).c_str(), nullptr, 10);
        at = end;
    }
    return std::nullopt;
}

std::optional<uint64_t> plus_uconst(std::string_view raw) {
    constexpr std::string_view op = "DW_OP_plus_uconst,";
    for (size_t at = raw.find(op); at != std::string_view::npos; at = raw.find(op, at + 1)) {
        std::string_view rest = raw.substr(at + op.size());
        rest.remove_prefix(std::min(rest.find_first_not_of(kSpace), rest.size()));
        if (rest.size() > 2 && rest.substr(0, 2) == "0x" && is_hex(rest[2])) return first_hex(rest);
        if (!rest.empty() && is_digit(rest[0])) {
            size_t end = 0;
            while (end < rest.size() && is_digit(rest[end])) ++end;
            return std::strtoull(std::string(rest.substr(0, end)).c_str(), nullptr, 10);
        }
    }
    return std::nullopt;
}

} // namespace

std::string attr_value(std::string_view raw) {
    const size_t open = raw.find('"');
    if (open != std::string_view::npos) {
        const size_t close = raw.find('"', open + 1);
        if (close != std::string_view::npos)
            return std::string(raw.substr(open + 1, close - open - 1));
    }
    return std::string(strip(raw));
}

std::optional<uint64_t> parse_addr(std::string_view raw) {
    const std::optional<uint64_t> addr = first_hex(raw);
    if (!addr || *addr == 0) return std::nullopt;
    return addr;
}

std::optional<uint64_t> parse_byte_size(std::string_view raw) {
    if (const std::optional<uint64_t> hex = first_hex(raw)) return hex;
    return first_decimal(raw);
}

std::optional<uint64_t> parse_member_location(std::string_view raw) {
    if (const std::optional<uint64_t> off = plus_uconst(raw)) return off;
    return parse_byte_size(raw);
}

TypeKind type_kind(std::string_view type_name) {
    const std::string_view raw = strip(type_name);
    if (raw.empty()) return {"i32", ""};
    if (raw.find('[') != std::string_view::npos) return {"array", ""};

    const size_t last = raw.find_last_not_of(" *");
    const std::string_view base = last == std::string_view::npos ? std::string_view{} : raw.substr(0, last + 1);
    for (const auto& [name, kind] : kPrimitives)
        if (name == base) return {std::string(kind), ""};
    return {"ptr", std::string(base)};
}

bool is_anonymous_type(std::string_view name) {
    if (name.empty()) return true;
    for (const std::string_view marker : {"(anonymous", "<anonymous", "__unnamed", "<unnamed", "(unnamed"})
        if (name.find(marker) != std::string_view::npos) return true;
    return false;
}

} // namespace augment::dwarf
