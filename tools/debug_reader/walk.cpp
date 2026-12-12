// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#include "walk.hpp"

#include <utility>

#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/DebugInfo/DIContext.h>
#include <llvm/DebugInfo/DWARF/DWARFContext.h>
#include <llvm/DebugInfo/DWARF/DWARFDebugLoc.h>
#include <llvm/DebugInfo/DWARF/DWARFDie.h>
#include <llvm/DebugInfo/DWARF/DWARFExpression.h>
#include <llvm/DebugInfo/DWARF/DWARFFormValue.h>
#include <llvm/DebugInfo/DWARF/DWARFUnit.h>
#include <llvm/Support/DataExtractor.h>
#include <llvm/Support/raw_ostream.h>

#include "text_rules.hpp"

namespace augment::dwarf {
namespace {

using llvm::DWARFAttribute;
using llvm::DWARFDie;
using llvm::DWARFFormValue;
using llvm::DWARFUnit;
namespace dw = llvm::dwarf;

DieClass classify(dw::Tag tag) {
    switch (tag) {
    case dw::DW_TAG_class_type:
    case dw::DW_TAG_structure_type:
    case dw::DW_TAG_union_type:
        return DieClass::Compound;
    case dw::DW_TAG_member:
        return DieClass::Member;
    case dw::DW_TAG_inheritance:
        return DieClass::Inheritance;
    case dw::DW_TAG_compile_unit:
    case dw::DW_TAG_subprogram:
    case dw::DW_TAG_namespace:
    case dw::DW_TAG_base_type:
    case dw::DW_TAG_typedef:
    case dw::DW_TAG_enumeration_type:
    case dw::DW_TAG_pointer_type:
    case dw::DW_TAG_const_type:
    case dw::DW_TAG_volatile_type:
    case dw::DW_TAG_array_type:
    case dw::DW_TAG_subroutine_type:
        return DieClass::End;
    default:
        return DieClass::Other;
    }
}

void print_location_list(llvm::raw_ostream& os, const DWARFFormValue& value, DWARFUnit& unit) {
    const llvm::DIDumpOptions opts;
    uint64_t offset = *value.getAsSectionOffset();
    if (value.getForm() == dw::DW_FORM_loclistx) {
        value.dump(os, opts);
        const std::optional<uint64_t> resolved = unit.getLoclistOffset(offset);
        if (!resolved) return;
        offset = *resolved;
    }
    unit.getLocationTable().dumpLocationList(&offset, os, unit.getBaseAddress(),
                                             unit.getContext().getDWARFObj(), &unit, opts, 0);
}

void print_expression(llvm::raw_ostream& os, const DWARFFormValue& value, DWARFUnit& unit) {
    const llvm::ArrayRef<uint8_t> expr = *value.getAsBlock();
    const llvm::DataExtractor data(
        llvm::StringRef(reinterpret_cast<const char*>(expr.data()), expr.size()),
        unit.getContext().isLittleEndian(), 0);
    llvm::DWARFExpression(data, unit.getAddressByteSize(), unit.getFormParams().Format)
        .print(os, llvm::DIDumpOptions(), &unit);
}

std::optional<std::string> dumped_value(const DWARFDie& die, const DWARFAttribute& attr) {
    DWARFUnit&            unit  = *die.getDwarfUnit();
    const DWARFFormValue& value = attr.Value;
    std::string           text;
    llvm::raw_string_ostream os(text);

    llvm::StringRef symbolic;
    if (const std::optional<uint64_t> constant = value.getAsUnsignedConstant())
        symbolic = dw::AttributeValueString(attr.Attr, *constant);

    if (!symbolic.empty()) {
        os << symbolic;
    } else if (attr.Attr == dw::DW_AT_low_pc &&
               value.getAsAddress() == dw::computeTombstoneAddress(unit.getAddressByteSize())) {
        os << "dead code";
    } else if (DWARFAttribute::mayHaveLocationList(attr.Attr) &&
               value.isFormClass(DWARFFormValue::FC_SectionOffset)) {
        print_location_list(os, value, unit);
    } else if (value.isFormClass(DWARFFormValue::FC_Exprloc) ||
               (DWARFAttribute::mayHaveLocationExpr(attr.Attr) &&
                value.isFormClass(DWARFFormValue::FC_Block))) {
        print_expression(os, value, unit);
    } else {
        value.dump(os, llvm::DIDumpOptions());
    }

    if (attr.Attr == dw::DW_AT_type) {
        const DWARFDie type = die.getAttributeValueAsReferencedDie(value).resolveTypeUnitReference();
        if (type && !type.isNULL()) {
            os << " \"";
            llvm::dumpTypeQualifiedName(type, os);
            os << '"';
        }
    }

    if (text.find('\n') != std::string::npos) return std::nullopt;
    return text;
}

Subprogram read_subprogram(const DWARFDie& die) {
    Subprogram sp;
    sp.offset = die.getOffset();
    for (const DWARFAttribute& attr : die.attributes()) {
        switch (attr.Attr) {
        case dw::DW_AT_linkage_name:
            if (const auto raw = dumped_value(die, attr)) sp.mangled = attr_value(*raw);
            break;
        case dw::DW_AT_name:
            if (const auto raw = dumped_value(die, attr); raw && !sp.mangled) sp.mangled = attr_value(*raw);
            break;
        case dw::DW_AT_low_pc:
            if (const auto raw = dumped_value(die, attr)) sp.low_pc = parse_addr(*raw);
            break;
        case dw::DW_AT_declaration:
            if (dumped_value(die, attr)) sp.is_decl = true;
            break;
        case dw::DW_AT_specification:
            if (const auto raw = dumped_value(die, attr)) sp.spec_offset = parse_addr(*raw);
            break;
        default:
            break;
        }
    }
    return sp;
}

DieAttrs read_attrs(const DWARFDie& die, bool member) {
    DieAttrs out;
    for (const DWARFAttribute& attr : die.attributes()) {
        const bool wanted = attr.Attr == dw::DW_AT_name ||
                            (member ? attr.Attr == dw::DW_AT_data_member_location || attr.Attr == dw::DW_AT_type
                                    : attr.Attr == dw::DW_AT_byte_size);
        if (!wanted) continue;
        const std::optional<std::string> raw = dumped_value(die, attr);
        if (!raw) continue;

        if (attr.Attr == dw::DW_AT_name) {
            out.name = attr_value(*raw);
        } else if (attr.Attr == dw::DW_AT_type) {
            out.type = attr_value(*raw);
        } else if (attr.Attr == dw::DW_AT_byte_size) {
            out.byte_size     = parse_byte_size(*raw);
            out.has_byte_size = true;
        } else {
            out.location     = parse_member_location(*raw);
            out.has_location = true;
        }
    }
    return out;
}

bool has_attrs(const DieAttrs& a) {
    return a.name || a.type || a.has_byte_size || a.has_location;
}

} // namespace

UnitEvents walk_unit(DWARFUnit& unit) {
    UnitEvents out;
    bool header_open = true;

    for (const llvm::DWARFDebugInfoEntry& entry : unit.dies()) {
        const DWARFDie die(&unit, &entry);
        if (die.isNULL()) continue;

        const dw::Tag tag = die.getTag();
        if (tag == dw::DW_TAG_subprogram) out.subprograms.push_back(read_subprogram(die));

        DieEvent ev;
        ev.cls = classify(tag);
        const bool member = ev.cls == DieClass::Member;
        const bool end    = ev.cls == DieClass::End;
        if (ev.cls == DieClass::Compound) header_open = true;

        if (member || (header_open && !end)) {
            DieAttrs attrs = read_attrs(die, member);
            if (has_attrs(attrs)) {
                ev.attrs = static_cast<uint32_t>(out.attrs.size());
                out.attrs.push_back(std::move(attrs));
            }
        }
        if (member || end) header_open = false;

        const bool plain = ev.attrs == DieEvent::kNoAttrs && (ev.cls == DieClass::Other || end);
        if (plain && !out.dies.empty()) {
            const DieEvent& last = out.dies.back();
            const bool last_plain = last.attrs == DieEvent::kNoAttrs;
            if (last_plain && (last.cls == ev.cls || last.cls == DieClass::End)) continue;
        }
        out.dies.push_back(ev);
    }
    return out;
}

} // namespace augment::dwarf
