#pragma once

#include "loader/elf_loader.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace anypsp::recompiler {

struct DiscoveredFunction {
    uint32_t start = 0;
    uint32_t end = 0; // exclusive
    std::string name;
    bool is_import_stub = false;
    std::string import_library;
    uint32_t import_nid = 0;
    std::set<uint32_t> internal_labels;
    std::map<uint32_t, std::set<uint32_t>> jump_tables; // `jr $reg` address -> case targets
};

struct CfgResult {
    std::map<uint32_t, DiscoveredFunction> functions;
    std::set<uint32_t> import_stubs;
    size_t unknown_opcodes = 0;
    size_t vfpu_opcodes = 0;
};

CfgResult analyze_cfg(const loader::LoadedElf& elf);

} // namespace anypsp::recompiler
