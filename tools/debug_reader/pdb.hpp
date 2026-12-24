#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace augment::pdb {

std::vector<std::pair<std::string, uint64_t>> read_rvas(const std::string& path);

} // namespace augment::pdb
