#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace anypsp::nid {

std::string NidRegistry::make_key(std::string_view library, uint32_t nid) {
    std::string key;
    key.reserve(library.size() + 10);
    key.append(library);
    key.push_back(':');
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08X", nid);
    key.append(buf);
    return key;
}

void NidRegistry::register_handler(const char* library, uint32_t nid, const char* name,
                                   NidHandler handler, bool implemented) {
    register_handler(std::string(library), nid, std::string(name), handler, implemented);
}

void NidRegistry::register_handler(std::string library, uint32_t nid, std::string name,
                                   NidHandler handler, bool implemented) {
    const std::string key = make_key(library, nid);
    auto it = by_lib_nid_.find(key);
    if (it != by_lib_nid_.end()) {
        if (!implemented) return; // a list of missing functions never hides a finished one
        auto& e = entries_[it->second];
        e.name = std::move(name);
        e.handler = handler;
        e.implemented = implemented;
        return;
    }

    const size_t idx = entries_.size();
    entries_.push_back(NidEntry{std::move(library), nid, std::move(name), handler, implemented});
    by_lib_nid_[key] = idx;
    if (by_nid_.find(nid) == by_nid_.end()) {
        by_nid_[nid] = idx;
    }
}

void NidRegistry::register_by_name(std::string library, std::string name, NidHandler handler,
                                   bool implemented) {
    const uint32_t nid = compute_nid(name);
    register_handler(std::move(library), nid, std::move(name), handler, implemented);
}

bool NidRegistry::register_firmware_variants(const char* library, const char* name,
                                             const char* source_library, uint32_t source_nid,
                                             std::initializer_list<uint32_t> ids) {
    const NidEntry* source = lookup(source_library, source_nid);
    if (!source || !source->implemented || !source->handler)
        return false;
    const NidHandler handler = source->handler;
    for (auto id : ids)
        register_handler(library, id, name, handler);
    return true;
}

void NidRegistry::name_pending(const char* library, const char* name,
                               std::initializer_list<uint32_t> ids) {
    for (auto id : ids) {
        const auto it = by_lib_nid_.find(make_key(library, id));
        if (it != by_lib_nid_.end() && !entries_[it->second].implemented)
            entries_[it->second].name = name;
    }
}

size_t NidRegistry::finish_by_name() {
    // "sceCtrl" and "sceCtrl_driver", "SysMemUserForUser" and "SysMemForKernel": the same functions for programs and drivers.
    const auto family = [](std::string_view library) {
        for (std::string_view end : {"_driver", "_user", "_lib", "UserForUser", "ForUser", "ForKernel"}) {
            if (library.size() > end.size() && library.ends_with(end)) return library.substr(0, library.size() - end.size());
        }
        return library;
    };
    const auto works = [this](const NidEntry& e) { return e.implemented && e.handler && !stand_ins_.contains(e.handler); };
    std::unordered_map<std::string, NidHandler> found;
    for (const NidEntry& e : entries_) {
        if (!works(e)) continue;
        found.emplace(e.library + '\n' + e.name, e.handler);
        found.emplace(std::string(family(e.library)) + "\n\n" + e.name, e.handler);
    }
    size_t finished = 0;
    for (NidEntry& e : entries_) {
        if (works(e)) continue;
        auto it = found.find(e.library + '\n' + e.name);
        if (it == found.end()) it = found.find(std::string(family(e.library)) + "\n\n" + e.name);
        if (it == found.end()) continue;
        e.handler = it->second;
        e.implemented = true;
        ++finished;
    }
    return finished;
}

const NidEntry* NidRegistry::lookup(std::string_view library, uint32_t nid) const {
    const std::string key = make_key(library, nid);
    auto it = by_lib_nid_.find(key);
    if (it != by_lib_nid_.end()) {
        return &entries_[it->second];
    }
    return nullptr;
}

const NidEntry* NidRegistry::lookup_by_nid(uint32_t nid) const {
    auto it = by_nid_.find(nid);
    if (it != by_nid_.end()) {
        return &entries_[it->second];
    }
    return nullptr;
}

void NidRegistry::set_aside(std::string_view library) {
    for (const NidEntry& entry : entries_) {
        if (entry.library == library) by_lib_nid_.erase(make_key(library, entry.nid));
    }
}

bool NidRegistry::has_library(std::string_view library) const {
    return std::any_of(entries_.begin(), entries_.end(),
                       [library](const NidEntry& entry) { return entry.library == library; });
}

void NidRegistry::clear() {
    entries_.clear();
    by_lib_nid_.clear();
    by_nid_.clear();
    stand_ins_.clear();
}

std::string generate_stub_source(std::string_view library, uint32_t nid,
                                 std::string_view name_hint) {
    std::ostringstream oss;
    oss << "// Auto-generated stub for " << library << " NID 0x"
        << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << nid;
    if (!name_hint.empty()) {
        oss << " (" << name_hint << ")";
    }
    oss << "\n";
    oss << "void stub_" << library << "_"
        << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << nid
        << "(anypsp::CpuContext* ctx) {\n"
        << "    ctx->report_missing_nid(\"" << library << "\", 0x"
        << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << nid << "u, \""
        << name_hint << "\");\n"
        << "}\n";
    return oss.str();
}

} // namespace anypsp::nid
