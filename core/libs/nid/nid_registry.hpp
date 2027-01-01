#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace anypsp {
struct CpuContext;
} // namespace anypsp

namespace anypsp::nid {

using NidHandler = void (*)(anypsp::CpuContext* ctx);

struct NidEntry {
    std::string library;
    uint32_t nid = 0;
    std::string name;
    NidHandler handler = nullptr;
    bool implemented = false;
    mutable uint64_t calls = 0; ///< by the program, for the run report
};

class NidRegistry {
public:
    void register_handler(std::string library, uint32_t nid, std::string name,
                          NidHandler handler, bool implemented = true);

    // For string literals. Not inline: the generated catalogs call it thousands of times,
    // and building the strings in each call made them take a minute to compile.
    void register_handler(const char* library, uint32_t nid, const char* name,
                          NidHandler handler, bool implemented = true);

    // Different firmware versions can assign distinct NIDs to the same export.
    void register_variants(const char* library, const char* name, NidHandler handler,
                           std::initializer_list<uint32_t> ids) {
        for (auto id : ids)
            register_handler(library, id, name, handler);
    }

    void register_by_name(std::string library, std::string name, NidHandler handler,
                          bool implemented = true);

    // Later firmware gives the same export new NIDs. Point `ids` at the handler
    // already registered for (source_library, source_nid). Returns false, and
    // registers nothing, when that source has no implemented handler.
    bool register_firmware_variants(const char* library, const char* name,
                                    const char* source_library, uint32_t source_nid,
                                    std::initializer_list<uint32_t> ids);

    // Give already registered, unimplemented entries their public name.
    void name_pending(const char* library, const char* name,
                      std::initializer_list<uint32_t> ids);

    /// `handler` only answers "fine" and stands for many functions: a working one of the same name is better.
    void stands_for_missing(NidHandler handler) { stand_ins_.insert(handler); }
    bool is_stand_in(NidHandler handler) const { return stand_ins_.contains(handler); }
    /// Gives each function that is missing, or has only a stand-in, the working one that the same library, or the same
    /// library for programs or for drivers, has under that name. Older firmware uses other NIDs for them. Returns how many.
    size_t finish_by_name();

    const NidEntry* lookup(std::string_view library, uint32_t nid) const;
    const NidEntry* lookup_by_nid(uint32_t nid) const;
    /// The program brings its own code for this library: lookup() no longer finds AnyPSP's functions.
    void set_aside(std::string_view library);
    /// Whether any function of the library is registered.
    bool has_library(std::string_view library) const;
    const std::vector<NidEntry>& entries() const { return entries_; }

    /// From now on writes each call of an implemented function, with its result, into a file.
    bool trace_calls(const char* path, bool append = false);

    void clear();

private:
    static std::string make_key(std::string_view library, uint32_t nid);

    std::vector<NidEntry> entries_;
    std::unordered_map<std::string, size_t> by_lib_nid_;
    std::unordered_map<uint32_t, size_t> by_nid_;
    std::unordered_set<NidHandler> stand_ins_;
};

/// Runs `call`, a function of a module that the program has loaded, and writes it into the file of trace_calls().
void trace_module_call(anypsp::CpuContext* ctx, const char* library, uint32_t nid, void (*call)(anypsp::CpuContext*, uint32_t),
                       uint32_t address);

/// Generates a clean C++20 stub snippet for an unimplemented NID.
std::string generate_stub_source(std::string_view library, uint32_t nid,
                                 std::string_view name_hint = "");

} // namespace anypsp::nid
