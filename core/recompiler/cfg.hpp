#pragma once

#include "loader/elf_loader.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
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
    std::set<uint32_t> entries; // addresses inside of it that the program jumps to from elsewhere
};

struct CfgResult {
    std::map<uint32_t, DiscoveredFunction> functions;
    std::set<uint32_t> import_stubs;
    size_t unknown_opcodes = 0;
    size_t vfpu_opcodes = 0;
};

/// Finds the functions of a program. `known_entries` are addresses that the program was seen to
/// call, from the report of an earlier run.
CfgResult analyze_cfg(const loader::LoadedElf& elf, std::span<const uint32_t> known_entries = {});

/// Where analyze_cfg() looks for code: starts and ends of the parts of a program that are not data.
std::vector<std::pair<uint32_t, uint32_t>> code_ranges(const loader::LoadedElf& elf);

} // namespace anypsp::recompiler
