// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace augment::dwarf {

struct Subprogram {
    uint64_t                   offset = 0;
    std::optional<std::string> mangled;
    std::optional<uint64_t>    low_pc;
    std::optional<uint64_t>    spec_offset;
    bool                       is_decl = false;
};

enum class DieClass : uint8_t { Compound, Member, Inheritance, End, Other };

struct DieAttrs {
    std::optional<std::string> name;
    std::optional<uint64_t>    byte_size;
    std::optional<uint64_t>    location;
    std::optional<std::string> type;
    bool                       has_byte_size = false;
    bool                       has_location  = false;
};

struct DieEvent {
    static constexpr uint32_t kNoAttrs = UINT32_MAX;

    DieClass cls   = DieClass::Other;
    uint32_t attrs = kNoAttrs;
};

struct UnitEvents {
    std::vector<Subprogram> subprograms;
    std::vector<DieEvent>   dies;
    std::vector<DieAttrs>   attrs;
};

struct Field {
    std::string name;
    uint64_t    offset = 0;
    std::string kind;
    std::string view;
};

struct Layout {
    std::string        name;
    uint64_t           size = 0;
    std::vector<Field> fields;
};

class RvaTable {
public:
    void add(const Subprogram& sp);
    void finish();
    const std::vector<std::pair<std::string, uint64_t>>& entries() const { return m_entries; }

private:
    bool insert(const std::string& name, uint64_t pc);

    std::vector<std::pair<std::string, uint64_t>>  m_entries;
    std::unordered_map<std::string, size_t>        m_index;
    std::unordered_map<uint64_t, std::string>      m_decls;
    std::vector<std::pair<uint64_t, uint64_t>>     m_pending;
};

class LayoutTable {
public:
    void add(DieClass cls, const DieAttrs* attrs);
    void finish() { flush_compound(); }
    const std::vector<Layout>& entries() const { return m_entries; }

private:
    enum class State { None, Compound, Member };

    void flush_member();
    void flush_compound();
    void set_field(Field field);

    std::vector<Layout>                     m_entries;
    std::unordered_map<std::string, size_t> m_index;

    State                      m_state  = State::None;
    bool                       m_header = false;
    std::optional<std::string> m_name;
    std::optional<uint64_t>    m_size;
    std::vector<Field>         m_fields;

    std::optional<std::string> m_member_name;
    std::optional<uint64_t>    m_member_offset;
    std::optional<std::string> m_member_type;
};

} // namespace augment::dwarf
