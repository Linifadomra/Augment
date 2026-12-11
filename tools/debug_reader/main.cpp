// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <llvm/DebugInfo/DWARF/DWARFContext.h>
#include <llvm/DebugInfo/DWARF/DWARFUnit.h>
#include <llvm/Object/Binary.h>
#include <llvm/Object/MachO.h>
#include <llvm/Object/MachOUniversal.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

#include "pdb.hpp"
#include "replay.hpp"
#include "walk.hpp"

namespace augment::dwarf {
namespace {

namespace obj = llvm::object;

struct Image {
    obj::OwningBinary<obj::Binary>                binary;
    std::vector<std::unique_ptr<obj::ObjectFile>> slices;
    std::vector<const obj::ObjectFile*>           objects;
};

std::vector<std::string> resolve_bundle(const std::string& path) {
    llvm::Expected<std::vector<std::string>> members = obj::MachOObjectFile::findDsymObjectMembers(path);
    if (!members) {
        llvm::errs() << "augment-debug-reader: " << path << ": " << llvm::toString(members.takeError()) << "\n";
        std::exit(1);
    }
    if (members->empty()) return {path};
    return *members;
}

Image open_image(const std::string& path) {
    Image img;
    llvm::Expected<obj::OwningBinary<obj::Binary>> binary = obj::createBinary(path);
    if (!binary) {
        llvm::errs() << "augment-debug-reader: " << path << ": " << llvm::toString(binary.takeError()) << "\n";
        std::exit(1);
    }
    img.binary = std::move(*binary);

    obj::Binary* bin = img.binary.getBinary();
    if (auto* object = llvm::dyn_cast<obj::ObjectFile>(bin)) {
        img.objects.push_back(object);
    } else if (auto* fat = llvm::dyn_cast<obj::MachOUniversalBinary>(bin)) {
        for (const auto& arch : fat->objects()) {
            llvm::Expected<std::unique_ptr<obj::MachOObjectFile>> slice = arch.getAsObjectFile();
            if (!slice) {
                llvm::errs() << "augment-debug-reader: " << path << ": skipping slice: "
                             << llvm::toString(slice.takeError()) << "\n";
                continue;
            }
            img.objects.push_back(slice->get());
            img.slices.push_back(std::move(*slice));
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

std::vector<UnitEvents> read_object(const std::string& path, size_t index, unsigned jobs) {
    size_t count = 0;
    {
        Image img = open_image(path);
        count = units_of(*llvm::DWARFContext::create(*img.objects[index])).size();
    }

    std::vector<UnitEvents>  events(count);
    std::atomic<size_t>      next{0};
    std::vector<std::thread> workers;
    for (unsigned j = 0; j < jobs; ++j) {
        workers.emplace_back([&] {
            Image img = open_image(path);
            std::unique_ptr<llvm::DWARFContext> ctx   = llvm::DWARFContext::create(*img.objects[index]);
            const std::vector<llvm::DWARFUnit*> units = units_of(*ctx);
            for (size_t i = next++; i < units.size(); i = next++) events[i] = walk_unit(*units[i]);
        });
    }
    for (std::thread& worker : workers) worker.join();
    return events;
}

void write_pdb_json(const std::vector<std::pair<std::string, uint64_t>>& rvas) {
    llvm::json::OStream json(llvm::outs());
    json.object([&] {
        json.attributeObject("rvas", [&] {
            for (const auto& [name, rva] : rvas) json.attribute(name, rva);
        });
    });
    llvm::outs() << "\n";
}

void write_json(const RvaTable& rvas, const LayoutTable& layouts) {
    llvm::json::OStream json(llvm::outs());
    json.object([&] {
        json.attributeObject("rvas", [&] {
            for (const auto& [name, pc] : rvas.entries()) json.attribute(name, pc);
        });
        json.attributeObject("structs", [&] {
            for (const Layout& layout : layouts.entries()) {
                json.attributeObject(layout.name, [&] {
                    json.attribute("size", layout.size);
                    json.attributeObject("fields", [&] {
                        for (const Field& field : layout.fields) {
                            json.attributeObject(field.name, [&] {
                                json.attribute("offset", field.offset);
                                json.attribute("kind", field.kind);
                                if (!field.view.empty()) json.attribute("view", field.view);
                            });
                        }
                    });
                });
            }
        });
    });
    llvm::outs() << "\n";
}

} // namespace

int run(int argc, char** argv) {
    const bool pdb_mode = argc > 1 && std::strcmp(argv[1], "--pdb") == 0;
    if (argc < (pdb_mode ? 3 : 2)) {
        llvm::errs() << "usage: augment-debug-reader <binary|.dSYM>\n"
                        "       augment-debug-reader --pdb <file.pdb>\n";
        return 2;
    }
    if (pdb_mode) {
        write_pdb_json(pdb::read_rvas(argv[2]));
        return 0;
    }
    const std::vector<std::string> paths = resolve_bundle(argv[1]);
    const unsigned jobs = std::max(1u, std::thread::hardware_concurrency());

    RvaTable    rvas;
    LayoutTable layouts;
    for (const std::string& path : paths) {
        const size_t objects = open_image(path).objects.size();
        for (size_t index = 0; index < objects; ++index) {
            for (const UnitEvents& unit : read_object(path, index, jobs)) {
                for (const Subprogram& sp : unit.subprograms) rvas.add(sp);
                for (const DieEvent& ev : unit.dies)
                    layouts.add(ev.cls, ev.attrs == DieEvent::kNoAttrs ? nullptr : &unit.attrs[ev.attrs]);
            }
        }
    }
    rvas.finish();
    layouts.finish();
    write_json(rvas, layouts);
    return 0;
}

} // namespace augment::dwarf

int main(int argc, char** argv) { return augment::dwarf::run(argc, argv); }
