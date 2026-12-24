#include <string_view>

#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

#include "pdb.hpp"
#include "symbols.hpp"

namespace augment {
namespace {

void write_field(llvm::json::OStream& json, const Field& field) {
    json.attributeObject(field.name, [&] {
        json.attribute("offset", field.offset);
        json.attribute("kind", field.type.kind);
        if (!field.type.view.empty()) json.attribute("view", field.type.view);
    });
}

void write_struct(llvm::json::OStream& json, const Struct& st) {
    json.attributeObject(st.name, [&] {
        json.attribute("size", st.size);
        json.attributeObject("fields", [&] {
            for (const Field& field : st.fields) write_field(json, field);
        });
    });
}

void write_json(const Symbols& symbols) {
    llvm::json::OStream json(llvm::outs());
    json.object([&] {
        json.attributeObject("rvas", [&] {
            for (const auto& [name, rva] : symbols.rvas) json.attribute(name, rva);
        });
        json.attributeObject("structs", [&] {
            for (const Struct& st : symbols.structs) write_struct(json, st);
        });
    });
    llvm::outs() << "\n";
}

} // namespace
} // namespace augment

int main(int argc, char** argv) {
    const bool is_pdb = argc == 3 && std::string_view(argv[1]) == "--pdb";
    if (argc != 2 && !is_pdb) {
        llvm::errs() << "usage: augment-debug-reader <binary|.dSYM>\n"
                        "       augment-debug-reader --pdb <file.pdb>\n";
        return 2;
    }
    if (is_pdb) augment::write_json({augment::pdb::read_rvas(argv[2]), {}});
    else augment::write_json(augment::read_dwarf(argv[1]));
    return 0;
}
