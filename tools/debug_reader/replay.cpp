// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#include "replay.hpp"

#include <utility>

#include "text_rules.hpp"

namespace augment::dwarf {

bool RvaTable::insert(const std::string& name, uint64_t pc) {
    if (name.empty() || m_index.count(name)) return false;
    m_index.emplace(name, m_entries.size());
    m_entries.emplace_back(name, pc);
    return true;
}

void RvaTable::add(const Subprogram& sp) {
    if (sp.spec_offset && sp.low_pc) {
        const auto decl = m_decls.find(*sp.spec_offset);
        if (decl == m_decls.end() || !insert(decl->second, *sp.low_pc))
            m_pending.emplace_back(*sp.spec_offset, *sp.low_pc);
    } else if (!sp.is_decl && sp.mangled && !sp.mangled->empty() && sp.low_pc) {
        insert(*sp.mangled, *sp.low_pc);
    } else if (sp.is_decl && sp.mangled && !sp.mangled->empty()) {
        m_decls[sp.offset] = *sp.mangled;
    }
}

void RvaTable::finish() {
    for (const auto& [spec_offset, pc] : m_pending) {
        const auto decl = m_decls.find(spec_offset);
        if (decl != m_decls.end()) insert(decl->second, pc);
    }
    m_pending.clear();
}

void LayoutTable::set_field(Field field) {
    for (Field& f : m_fields) {
        if (f.name == field.name) {
            f = std::move(field);
            return;
        }
    }
    m_fields.push_back(std::move(field));
}

void LayoutTable::flush_member() {
    if (m_member_name && !m_member_name->empty() && m_member_offset) {
        TypeKind tk = type_kind(m_member_type ? *m_member_type : std::string());
        set_field(Field{*m_member_name, *m_member_offset, std::move(tk.kind), std::move(tk.view)});
    }
    m_member_name.reset();
    m_member_offset.reset();
    m_member_type.reset();
    if (m_state == State::Member) m_state = State::Compound;
}

void LayoutTable::flush_compound() {
    flush_member();
    if (m_name && !is_anonymous_type(*m_name) && !m_fields.empty()) {
        Layout layout{*m_name, m_size.value_or(0), m_fields};
        const auto prev = m_index.find(*m_name);
        if (prev == m_index.end()) {
            m_index.emplace(*m_name, m_entries.size());
            m_entries.push_back(std::move(layout));
        } else if (m_fields.size() > m_entries[prev->second].fields.size()) {
            m_entries[prev->second] = std::move(layout);
        }
    }
    m_name.reset();
    m_size.reset();
    m_fields.clear();
    m_header = false;
    m_state  = State::None;
}

void LayoutTable::add(DieClass cls, const DieAttrs* attrs) {
    const bool open = m_state != State::None;
    switch (cls) {
    case DieClass::Compound:
        flush_compound();
        m_state  = State::Compound;
        m_header = true;
        break;
    case DieClass::Member:
        if (open) {
            flush_member();
            m_header = false;
            m_state  = State::Member;
        }
        break;
    case DieClass::End:
        flush_compound();
        break;
    case DieClass::Inheritance:
    case DieClass::Other:
        if (open) flush_member();
        break;
    }

    if (!attrs) return;
    if (m_state == State::Member) {
        if (attrs->name) m_member_name = attrs->name;
        if (attrs->has_location) m_member_offset = attrs->location;
        if (attrs->type) m_member_type = attrs->type;
    } else if (m_state == State::Compound && m_header) {
        if (attrs->name) m_name = attrs->name;
        if (attrs->has_byte_size) m_size = attrs->byte_size;
    }
}

} // namespace augment::dwarf
