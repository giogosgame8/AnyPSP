#include "libs/prx/prx_registry.hpp"

#include <cstdio>

int main() {
    anypsp::nid::NidRegistry registry;
    anypsp::prx::register_all_prx_modules(registry);
    for (const auto& entry : registry.entries()) {
        std::printf("%s\t%08X\t%s\t%d\n", entry.library.c_str(), entry.nid,
                    entry.name.c_str(), entry.implemented ? (registry.is_stand_in(entry.handler) ? 2 : 1) : 0);
    }
}
