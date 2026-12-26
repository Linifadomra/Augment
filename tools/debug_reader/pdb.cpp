#include "pdb.hpp"

#include <cstdlib>
#include <memory>
#include <unordered_map>

#include <llvm/DebugInfo/CodeView/CVRecord.h>
#include <llvm/DebugInfo/CodeView/SymbolDeserializer.h>
#include <llvm/DebugInfo/CodeView/SymbolRecord.h>
#include <llvm/DebugInfo/MSF/MappedBlockStream.h>
#include <llvm/DebugInfo/PDB/IPDBSession.h>
#include <llvm/DebugInfo/PDB/Native/DbiModuleList.h>
#include <llvm/DebugInfo/PDB/Native/DbiStream.h>
#include <llvm/DebugInfo/PDB/Native/ModuleDebugStream.h>
#include <llvm/DebugInfo/PDB/Native/NativeSession.h>
#include <llvm/DebugInfo/PDB/Native/PDBFile.h>
#include <llvm/DebugInfo/PDB/Native/RawConstants.h>
#include <llvm/DebugInfo/PDB/Native/SymbolStream.h>
#include <llvm/DebugInfo/PDB/PDB.h>
#include <llvm/Object/COFF.h>
#include <llvm/Support/BinaryStreamReader.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/raw_ostream.h>

namespace augment::pdb {
namespace {

namespace cv = llvm::codeview;

void warn(const std::string& path, const std::string& what, llvm::Error error) {
    llvm::errs() << "augment-debug-reader: " << path << ": " << what << ": " << llvm::toString(std::move(error))
                 << "\n";
}

[[noreturn]] void fail(const std::string& path, llvm::Error error) {
    llvm::errs() << "augment-debug-reader: " << path << ": " << llvm::toString(std::move(error)) << "\n";
    std::exit(1);
}

bool is_proc(cv::SymbolKind kind) {
    switch (kind) {
    case cv::S_GPROC32:
    case cv::S_LPROC32:
    case cv::S_GPROC32_ID:
    case cv::S_LPROC32_ID:
    case cv::S_LPROC32_DPC:
    case cv::S_LPROC32_DPC_ID:
        return true;
    default:
        return false;
    }
}

void read_sections(const std::string& path, llvm::pdb::PDBFile& file, llvm::pdb::DbiStream& dbi,
                   llvm::pdb::DbgHeaderType type, std::vector<uint32_t>& section_va) {
    const uint32_t stream_index = dbi.getDebugStreamIndex(type);
    if (stream_index == llvm::pdb::kInvalidStreamIndex) return;

    const std::unique_ptr<llvm::msf::MappedBlockStream> stream = file.createIndexedStream(stream_index);
    if (!stream || stream->getLength() % sizeof(llvm::object::coff_section) != 0) return;

    llvm::ArrayRef<llvm::object::coff_section> headers;
    llvm::BinaryStreamReader reader(*stream);
    if (llvm::Error error = reader.readArray(headers, stream->getLength() / sizeof(llvm::object::coff_section))) {
        warn(path, "skipping section headers", std::move(error));
        return;
    }
    if (headers.size() > section_va.size()) section_va.resize(headers.size());
    for (size_t i = 0; i < headers.size(); ++i) section_va[i] = headers[i].VirtualAddress;
}

uint64_t rva_at(const std::vector<uint32_t>& section_va, uint16_t segment, uint32_t offset) {
    if (segment == 0 || segment > section_va.size()) return 0;
    return uint64_t{section_va[segment - 1]} + offset;
}

class ProcTable {
public:
    void add(const std::string& name, uint64_t rva) {
        const auto found = m_index.find(name);
        if (found == m_index.end()) {
            m_index.emplace(name, m_entries.size());
            m_entries.emplace_back(name, rva);
        } else if (rva > m_entries[found->second].second) {
            m_entries[found->second].second = rva;
        }
    }

    void add_missing(const std::string& name, uint64_t rva) {
        if (m_index.emplace(name, m_entries.size()).second) m_entries.emplace_back(name, rva);
    }

    std::vector<std::pair<std::string, uint64_t>> take() { return std::move(m_entries); }

private:
    std::vector<std::pair<std::string, uint64_t>> m_entries;
    std::unordered_map<std::string, size_t>       m_index;
};

void read_publics(const std::string& path, llvm::pdb::PDBFile& file, const std::vector<uint32_t>& section_va,
                  ProcTable& table) {
    llvm::Expected<llvm::pdb::SymbolStream&> symbols = file.getPDBSymbolStream();
    if (!symbols) fail(path, symbols.takeError());

    bool had_error = false;
    for (const cv::CVSymbol& symbol : symbols->getSymbols(&had_error)) {
        if (symbol.kind() != cv::S_PUB32) continue;
        llvm::Expected<cv::PublicSym32> entry = cv::SymbolDeserializer::deserializeAs<cv::PublicSym32>(symbol);
        if (!entry) {
            warn(path, "skipping public symbol", entry.takeError());
            continue;
        }
        const bool     is_function = (entry->Flags & cv::PublicSymFlags::Function) != cv::PublicSymFlags::None;
        const uint64_t rva         = rva_at(section_va, entry->Segment, entry->Offset);
        if (is_function && rva != 0) table.add_missing(entry->Name.str(), rva);
    }
    if (had_error) llvm::errs() << "augment-debug-reader: " << path << ": public symbols end in an unreadable record\n";
}

} // namespace

std::vector<std::pair<std::string, uint64_t>> read_rvas(const std::string& path) {
    std::unique_ptr<llvm::pdb::IPDBSession> session;
    if (llvm::Error error = llvm::pdb::loadDataForPDB(llvm::pdb::PDB_ReaderType::Native, path, session))
        fail(path, std::move(error));
    llvm::pdb::PDBFile& file = static_cast<llvm::pdb::NativeSession&>(*session).getPDBFile();

    llvm::Expected<llvm::pdb::DbiStream&> dbi = file.getPDBDbiStream();
    if (!dbi) fail(path, dbi.takeError());

    std::vector<uint32_t> section_va;
    read_sections(path, file, *dbi, llvm::pdb::DbgHeaderType::SectionHdr, section_va);
    read_sections(path, file, *dbi, llvm::pdb::DbgHeaderType::SectionHdrOrig, section_va);

    ProcTable table;
    const llvm::pdb::DbiModuleList& modules = dbi->modules();
    for (uint32_t i = 0; i < modules.getModuleCount(); ++i) {
        const llvm::pdb::DbiModuleDescriptor module = modules.getModuleDescriptor(i);
        const uint16_t stream_index = module.getModuleStreamIndex();
        if (stream_index == llvm::pdb::kInvalidStreamIndex) continue;

        llvm::pdb::ModuleDebugStreamRef stream(module, file.createIndexedStream(stream_index));
        if (llvm::Error error = stream.reload()) {
            warn(path, "skipping module " + module.getModuleName().str(), std::move(error));
            continue;
        }

        bool had_error = false;
        for (const cv::CVSymbol& symbol : stream.symbols(&had_error)) {
            if (!is_proc(symbol.kind())) continue;
            llvm::Expected<cv::ProcSym> proc = cv::SymbolDeserializer::deserializeAs<cv::ProcSym>(symbol);
            if (!proc) {
                warn(path, "skipping procedure record in " + module.getModuleName().str(), proc.takeError());
                continue;
            }

            const std::string name = proc->Name.trim(" `\r\n").str();
            const uint64_t    rva  = rva_at(section_va, proc->Segment, proc->CodeOffset);
            if (!name.empty() && rva != 0) table.add(name, rva);
        }
        if (had_error)
            llvm::errs() << "augment-debug-reader: " << path << ": symbols of " << module.getModuleName()
                         << " end in an unreadable record\n";
    }
    read_publics(path, file, section_va, table);
    return table.take();
}

} // namespace augment::pdb
