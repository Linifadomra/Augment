#include "symbols.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/DebugInfo/DWARF/DWARFContext.h>
#include <llvm/DebugInfo/DWARF/DWARFDie.h>
#include <llvm/DebugInfo/DWARF/DWARFTypePrinter.h>
#include <llvm/DebugInfo/DWARF/DWARFUnit.h>
#include <llvm/Object/Binary.h>
#include <llvm/Object/MachO.h>
#include <llvm/Object/MachOUniversal.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/raw_ostream.h>

namespace augment {
namespace {

using llvm::DWARFDie;
namespace dw  = llvm::dwarf;
namespace obj = llvm::object;

struct Base {
    std::string name;
    uint64_t    offset = 0;
};

struct Compound : Struct {
    std::vector<Base> bases;
};

struct Function {
    std::string name;
    uint64_t    offset         = 0;
    uint64_t    pc             = 0;
    uint64_t    declaration    = 0;
    bool        is_declaration = false;
};

struct Unit {
    std::vector<Function> functions;
    std::vector<Compound> compounds;
};

const std::unordered_map<std::string, std::string> primitives = {
    {"void", "void"},     {"bool", "u8"},           {"_Bool", "u8"},
    {"char", "i8"},       {"signed char", "i8"},    {"unsigned char", "u8"},
    {"short", "i16"},     {"unsigned short", "u16"},
    {"int", "i32"},       {"unsigned int", "u32"},  {"unsigned", "u32"},
    {"long", "i32"},      {"unsigned long", "u32"},
    {"long long", "i64"}, {"unsigned long long", "u64"},
    {"u8", "u8"},         {"s8", "i8"},             {"u16", "u16"},
    {"s16", "i16"},       {"u32", "u32"},           {"s32", "i32"},
    {"f32", "f32"},       {"float", "f32"},         {"f64", "f64"},
    {"double", "f64"},    {"size_t", "u64"},        {"ptrdiff_t", "i64"},
};

bool is_anonymous(const std::string& name) {
    for (const char* marker : {"(anonymous", "<anonymous", "__unnamed", "<unnamed", "(unnamed"})
        if (name.find(marker) != std::string::npos) return true;
    return name.empty();
}

std::string name_of(const DWARFDie& die) {
    const char* name = dw::toString(die.find(dw::DW_AT_name), nullptr);
    return name ? name : "";
}

uint64_t number(const DWARFDie& die, dw::Attribute attr) {
    return dw::toUnsigned(die.find(attr), 0);
}

DWARFDie type_of(const DWARFDie& die) {
    return die.getAttributeValueAsReferencedDie(dw::DW_AT_type).resolveTypeUnitReference();
}

std::string enum_kind(uint64_t size) {
    switch (size) {
    case 0:  return "array";
    case 1:  return "u8";
    case 2:  return "u16";
    case 8:  return "i64";
    default: return "i32";
    }
}

bool is_named_compound(const DWARFDie& die) {
    switch (die.getTag()) {
    case dw::DW_TAG_class_type:
    case dw::DW_TAG_structure_type:
    case dw::DW_TAG_union_type:
        return !is_anonymous(name_of(die));
    default:
        return false;
    }
}

std::string type_name(const DWARFDie& type) {
    std::string name;
    llvm::raw_string_ostream os(name);
    llvm::dumpTypeQualifiedName(type, os);
    os.flush();
    return name;
}

bool is_pointer(const std::string& name) {
    return name.back() == '*' || name.back() == '&' || name.find("(*") != std::string::npos;
}

Kind pointer_kind(std::string name) {
    name.erase(name.find_last_not_of(" *&") + 1);
    const bool is_function = name.find('(') != std::string::npos;
    if (is_function || primitives.count(name)) return {"ptr", ""};
    return {"ptr", name};
}

std::string sized_kind(const std::string& kind, uint64_t size) {
    if (size == 8 && kind == "i32") return "i64";
    if (size == 8 && kind == "u32") return "u64";
    return kind;
}

Kind kind_of(const DWARFDie& type) {
    if (!type) return {"void", ""};

    const std::string name = type_name(type);
    if (name.empty()) return {"i32", ""};
    if (name.find('[') != std::string::npos) return {"array", ""};
    if (is_pointer(name)) return pointer_kind(name);

    const auto primitive = primitives.find(name);
    if (primitive != primitives.end()) return {sized_kind(primitive->second, number(type, dw::DW_AT_byte_size)), ""};
    if (is_named_compound(type)) return {"struct:" + name_of(type), name_of(type)};

    switch (type.getTag()) {
    case dw::DW_TAG_typedef:
    case dw::DW_TAG_const_type:
    case dw::DW_TAG_volatile_type:
        return kind_of(type_of(type));
    case dw::DW_TAG_enumeration_type:
        return {enum_kind(number(type, dw::DW_AT_byte_size)), ""};
    default:
        return {"array", ""};
    }
}

Function read_function(const DWARFDie& die) {
    Function fn;
    const char* mangled = dw::toString(die.find(dw::DW_AT_linkage_name), nullptr);
    fn.name           = mangled ? mangled : name_of(die);
    fn.offset         = die.getOffset();
    fn.is_declaration = die.find(dw::DW_AT_declaration).has_value();
    if (const DWARFDie declaration = die.getAttributeValueAsReferencedDie(dw::DW_AT_specification))
        fn.declaration = declaration.getOffset();

    const uint64_t pc = dw::toAddress(die.find(dw::DW_AT_low_pc), 0);
    if (pc != dw::computeTombstoneAddress(die.getDwarfUnit()->getAddressByteSize())) fn.pc = pc;
    return fn;
}

Compound read_compound(const DWARFDie& die) {
    Compound c;
    c.name = name_of(die);
    c.size = number(die, dw::DW_AT_byte_size);
    for (const DWARFDie& child : die.children()) {
        const auto offset = dw::toUnsigned(child.find(dw::DW_AT_data_member_location));
        if (!offset) continue;
        const std::string name = name_of(child);
        if (child.getTag() == dw::DW_TAG_inheritance) c.bases.push_back({kind_of(type_of(child)).view, *offset});
        if (child.getTag() == dw::DW_TAG_member && !name.empty())
            c.fields.push_back({name, *offset, kind_of(type_of(child))});
    }
    return c;
}

void visit(const DWARFDie& die, Unit& unit) {
    if (die.getTag() == dw::DW_TAG_subprogram) unit.functions.push_back(read_function(die));
    for (const DWARFDie& child : die.children()) visit(child, unit);
    if (is_named_compound(die) && number(die, dw::DW_AT_byte_size)) unit.compounds.push_back(read_compound(die));
}

class RvaTable {
public:
    void add(const Function& fn) {
        if (fn.declaration && fn.pc) {
            if (!add_declared(fn)) m_pending.push_back(fn);
        } else if (fn.is_declaration) {
            m_declared.emplace(fn.offset, fn.name);
        } else if (fn.pc) {
            insert(fn.name, fn.pc);
        }
    }

    Rvas take() {
        for (const Function& fn : m_pending) add_declared(fn);
        return std::move(m_rvas);
    }

private:
    bool add_declared(const Function& fn) {
        const auto it = m_declared.find(fn.declaration);
        if (it == m_declared.end()) return false;
        insert(it->second, fn.pc);
        return true;
    }

    void insert(const std::string& name, uint64_t pc) {
        if (!name.empty() && m_names.insert(name).second) m_rvas.emplace_back(name, pc);
    }

    Rvas                                      m_rvas;
    std::unordered_set<std::string>           m_names;
    std::unordered_map<uint64_t, std::string> m_declared;
    std::vector<Function>                     m_pending;
};

class StructTable {
public:
    void add(Compound c) {
        const auto [it, is_new] = m_index.emplace(c.name, m_compounds.size());
        if (is_new) m_compounds.push_back(std::move(c));
        else if (c.fields.size() > m_compounds[it->second].fields.size()) m_compounds[it->second] = std::move(c);
    }

    std::vector<Struct> take() {
        std::vector<Struct> structs;
        for (Compound& c : m_compounds) add_inherited(c);
        for (Compound& c : m_compounds)
            if (!c.fields.empty()) structs.push_back(std::move(c));
        return structs;
    }

private:
    void add_inherited(Compound& c) {
        for (const Base& base : std::exchange(c.bases, {})) {
            const auto it = m_index.find(base.name);
            if (it == m_index.end()) continue;
            Compound& parent = m_compounds[it->second];
            add_inherited(parent);
            for (Field field : parent.fields) {
                if (has_field(c, field.name)) continue;
                field.offset += base.offset;
                c.fields.push_back(std::move(field));
            }
        }
    }

    static bool has_field(const Struct& st, const std::string& name) {
        return std::any_of(st.fields.begin(), st.fields.end(), [&](const Field& f) { return f.name == name; });
    }

    std::vector<Compound>                   m_compounds;
    std::unordered_map<std::string, size_t> m_index;
};

struct Image {
    obj::OwningBinary<obj::Binary>                binary;
    std::vector<std::unique_ptr<obj::ObjectFile>> slices;
    std::vector<const obj::ObjectFile*>           objects;
};

std::string error_prefix(const std::string& path) { return "augment-debug-reader: " + path + ": "; }

std::vector<std::string> resolve_bundle(const std::string& path) {
    llvm::ExitOnError check(error_prefix(path));
    std::vector<std::string> members = check(obj::MachOObjectFile::findDsymObjectMembers(path));
    return members.empty() ? std::vector{path} : members;
}

Image open_image(const std::string& path) {
    llvm::ExitOnError check(error_prefix(path));
    Image img;
    img.binary = check(obj::createBinary(path));

    obj::Binary* binary = img.binary.getBinary();
    if (auto* object = llvm::dyn_cast<obj::ObjectFile>(binary)) img.objects.push_back(object);
    if (auto* fat = llvm::dyn_cast<obj::MachOUniversalBinary>(binary)) {
        for (const auto& arch : fat->objects()) {
            img.slices.push_back(check(arch.getAsObjectFile()));
            img.objects.push_back(img.slices.back().get());
        }
    }
    return img;
}

std::vector<llvm::DWARFUnit*> units_of(llvm::DWARFContext& ctx) {
    std::vector<llvm::DWARFUnit*> units;
    for (const auto& unit : ctx.info_section_units()) units.push_back(unit.get());
    for (const auto& unit : ctx.dwo_info_section_units()) units.push_back(unit.get());
    return units;
}

std::vector<Unit> read_units(const std::string& path, size_t object, size_t count) {
    std::vector<Unit>   units(count);
    std::atomic<size_t> next{0};
    const auto work = [&] {
        const Image img     = open_image(path);
        const auto  context = llvm::DWARFContext::create(*img.objects[object]);
        const auto  dwarf   = units_of(*context);
        for (size_t i = next++; i < count; i = next++) visit(dwarf[i]->getUnitDIE(false), units[i]);
    };

    std::vector<std::thread> workers(std::max(1u, std::thread::hardware_concurrency()));
    for (std::thread& worker : workers) worker = std::thread(work);
    for (std::thread& worker : workers) worker.join();
    return units;
}

} // namespace

Symbols read_dwarf(const std::string& path) {
    RvaTable    rvas;
    StructTable structs;
    for (const std::string& member : resolve_bundle(path)) {
        const Image img = open_image(member);
        for (size_t object = 0; object < img.objects.size(); ++object) {
            const size_t count = units_of(*llvm::DWARFContext::create(*img.objects[object])).size();
            for (Unit& unit : read_units(member, object, count)) {
                for (const Function& fn : unit.functions) rvas.add(fn);
                for (Compound& c : unit.compounds) structs.add(std::move(c));
            }
        }
    }
    return {rvas.take(), structs.take()};
}

} // namespace augment
