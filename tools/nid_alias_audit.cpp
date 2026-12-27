// Dumps the full PRX NID registry including each entry's handler address.
//
// Complements anypsp-nid-dump (which omits handler identity): the handler
// pointer lets offline analysis tell apart entries that share an implementation
// - e.g. catalog aliases that silently fell back to the pending stub because
// their vt_alias target was not registered when the catalog ran.
//
// Output: one entry per line, tab-separated:
//   library  nid(hex,8)  name  implemented(0/1)  handler(unsigned 64-bit hex)
#include "libs/prx/prx_registry.hpp"

#include <cstdint>
#include <cstdio>

int main() {
    anypsp::nid::NidRegistry registry;
    anypsp::prx::register_all_prx_modules(registry);
    for (const auto& entry : registry.entries()) {
        std::printf("%s\t%08X\t%s\t%d\t%llX\n", entry.library.c_str(), entry.nid,
                    entry.name.c_str(), entry.implemented ? 1 : 0,
                    static_cast<unsigned long long>(
                        reinterpret_cast<std::uintptr_t>(entry.handler)));
    }
}