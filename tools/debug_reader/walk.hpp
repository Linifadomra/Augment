// Augment Copyright (C) 2026 Liam
//
// Licensed under the MIT License.
// See LICENSE for details.

#pragma once

#include "replay.hpp"

namespace llvm {
class DWARFUnit;
}

namespace augment::dwarf {

UnitEvents walk_unit(llvm::DWARFUnit& unit);

} // namespace augment::dwarf
