#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <iostream>
#include <vector>

namespace anypsp::prx {
namespace {

void sceIoWrite(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t buf_addr = ctx->r[5];
    const uint32_t size = ctx->r[6];

    if ((fd == 1 || fd == 2) && ctx->mem != nullptr && size > 0) {
        std::vector<char> host_buf(size);
        ctx->mem->read_block(buf_addr, host_buf.data(), size);
        auto& stream = (fd == 1) ? std::cout : std::cerr;
        stream.write(host_buf.data(), static_cast<std::streamsize>(size));
        stream.flush();
        ctx->r[2] = size;
        return;
    }

    ctx->r[2] = 0x80020323u; // SCE_ERROR_ERRNO_INVALID_FILE_DESCRIPTOR
}

void sceIoOpen(CpuContext* ctx) {
    ctx->r[2] = 0x80020001u; // Placeholder until host VFS sandbox is wired
}

void sceIoClose(CpuContext* ctx) {
    ctx->r[2] = 0;
}

} // namespace

void register_sce_io(nid::NidRegistry& reg) {
    reg.register_by_name("IoFileMgrForUser", "sceIoWrite", &sceIoWrite);
    reg.register_by_name("IoFileMgrForUser", "sceIoOpen", &sceIoOpen, false);
    reg.register_by_name("IoFileMgrForUser", "sceIoClose", &sceIoClose);
}

} // namespace anypsp::prx
