// What the PSP's own menu asks of the drivers and no game does. The menu itself runs from the user's
// copy of the firmware. How these behave is known from public notes only (uOFW, JPCSP and PPSSPP).

#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

namespace anypsp::prx {
namespace {

/// Whether this is the readable text that says which firmware this is.
bool is_version_text(const std::vector<uint8_t>& data) {
    constexpr std::string_view kStart = "release:";
    return data.size() >= kStart.size() && std::equal(kStart.begin(), kStart.end(), data.begin());
}

// sceResmgr_9DC14891(buffer, size, size of the result*): decrypts flash0:/vsh/etc/index_*.dat in place.
// AnyPSP has none of the PSP's keys, and does not need them here: the file says the same kind of
// thing as version.txt next to it, which is readable. So the menu gets that one.
void read_version_index(CpuContext* ctx) {
    constexpr const char* kReadable = "flash0:/vsh/etc/version.txt";
    const uint32_t buffer = ctx->r[4], size = ctx->r[5], result_size = ctx->r[6];
    std::vector<uint8_t> text(size);
    ctx->mem->read_block(buffer, text.data(), size);
    if (!is_version_text(text)) {
        if (vfs_read_file(kReadable, text) != 0 || !is_version_text(text) || text.size() > size) {
            std::fprintf(stderr, "[AnyPSP] The PSP's menu needs a readable %s\n", kReadable);
            ctx->r[2] = 0xFFFFFFFFu;
            return;
        }
        ctx->mem->write_block(buffer, text.data(), text.size());
    }
    if (result_size != 0) ctx->mem->write_u32(result_size, static_cast<uint32_t>(text.size()));
    ctx->r[2] = 0;
}

// The kind of display panel, never 0. This is what a console with the first kind says.
void display_panel(CpuContext* ctx) { ctx->r[2] = 0x0103000Bu; }

// Called once at the start. What it is for is not known, only that 0 is fine.
void headphone_start(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_menu_drivers(nid::NidRegistry& reg) {
    reg.register_handler("sceResmgr", 0x9DC14891u, "sceResmgr_9DC14891", &read_version_index, true);
    reg.register_handler("sceDisplay_driver", 0x996881D2u, "sceDisplay_driver_996881D2", &display_panel, true);
    reg.register_handler("sceHprm_driver", 0xDC895B2Bu, "sceHprm_driver_DC895B2B", &headphone_start, true);
}

} // namespace anypsp::prx
