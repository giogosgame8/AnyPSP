// sceVideocodec: decodes single H.264 pictures on the Media Engine, for programs that read video
// files themselves. sceMpeg has its own implementation. What the calls write follows the notes in
// JPCSP, which were made with recordings from a PSP; no recordings of our own exist.
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

enum Type : uint32_t { kAvc = 0, kMpeg4 = 1 };

// Offsets in the context.
constexpr uint32_t kMagic = 0x00, kVersion = 0x04, kStatus = 0x08, kWorkArea = 0x0C, kInfo = 0x10, kEdram = 0x14;
constexpr uint32_t kEdramBytes = 0x18, kWorkBytes = 0x20, kData = 0x24, kDataBytes = 0x28, kPlanes = 0x2C;
constexpr uint32_t kDetails = 0x30, kSei = 0x50, kEdramBase = 0x5C, kContextBytes = 0x60;

constexpr uint32_t kFailed = 0xFFFFFFFFu;
constexpr uint32_t kAvcInvalidValue = 0x806201FEu;
constexpr uint32_t kKernelPartition = 1;
constexpr uint32_t kTicksPerSecond = 90000;
constexpr uint64_t kDecodeMicroseconds = 4000, kDeleteMicroseconds = 40000;

struct Decoder {
    media::AvcDecoder avc;
    std::deque<media::Picture> pictures; ///< decoded, but not given to the program yet
    uint32_t width = 0, height = 0;
    uint32_t frames = 0;
};

/// What outlives sceVideocodecStop.
struct Memory {
    uint32_t edram = 0;
    uint32_t planes = 0, planes_bytes = 0;
};

// By address of the context.
std::unordered_map<uint32_t, Decoder> g_decoders;
std::unordered_map<uint32_t, Memory> g_memory;
GuestMemory* g_owner = nullptr;

bool open(CpuContext* ctx) {
    if (g_owner != ctx->mem) {
        g_decoders.clear();
        g_memory.clear();
        g_owner = ctx->mem;
    }
    ctx->r[2] = kFailed;
    return guest_range_valid(ctx->mem, ctx->r[4], kContextBytes);
}

void wait(CpuContext* ctx, uint64_t microseconds) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
}

/// (context, type): says how much memory the decoder needs.
void sceVideocodecOpen(CpuContext* ctx) {
    constexpr uint32_t kMagicValue = 0x05100601;
    if (!open(ctx) || ctx->r[5] > kMpeg4) return;
    GuestMemory& memory = *ctx->mem;
    const uint32_t context = ctx->r[4];
    memory.write_u32(context + kMagic, kMagicValue);
    if (ctx->r[5] == kAvc) {
        constexpr uint32_t kFrameBytes = 0x1F6400, kAvcWorkBytes = 0x15C00;
        memory.write_u32(context + kStatus, 1);
        memory.write_u32(context + kEdramBytes, 0x3C2C);
        memory.write_u32(context + kWorkBytes, kAvcWorkBytes);
        const uint32_t info = memory.read_u32(context + kInfo);
        if (guest_range_valid(&memory, info, 8)) {
            memory.write_u32(info, kFrameBytes);
            memory.write_u32(info + 4, kAvcWorkBytes);
        }
    } else {
        memory.write_u32(context + kStatus, 0);
        memory.write_u32(context + kEdramBytes, 0x264C);
        memory.write_u32(context + kWorkBytes, 0xB69E3);
    }
    ctx->r[2] = 0;
}

void sceVideocodecInit(CpuContext* ctx) {
    if (!open(ctx)) return;
    ctx->mem->write_u32(ctx->r[4] + kWorkArea, ctx->mem->read_u32(ctx->r[4] + kEdram) + 8);
    ctx->r[2] = 0;
}

void sceVideocodecGetVersion(CpuContext* ctx) {
    if (!open(ctx)) return;
    ctx->mem->write_u32(ctx->r[4] + kVersion, 0x78);
    ctx->r[2] = 0;
}

void release_edram(GuestMemory& memory, uint32_t context) {
    uint32_t& edram = g_memory[context].edram;
    if (edram) sysmem::release(edram);
    edram = 0;
    memory.write_u32(context + kEdram, 0);
    memory.write_u32(context + kEdramBase, 0);
}

void sceVideocodecGetEDRAM(CpuContext* ctx) {
    constexpr uint32_t kMost = 0x100000;
    if (!open(ctx)) return;
    GuestMemory& memory = *ctx->mem;
    const uint32_t context = ctx->r[4], bytes = memory.read_u32(context + kEdramBytes);
    release_edram(memory, context);
    if (bytes > kMost) return;
    const uint32_t start = sysmem::allocate(kKernelPartition, sysmem::Placement::High, (bytes + 63u) | 63u);
    if (start == 0) return;
    g_memory[context].edram = start;
    memory.write_u32(context + kEdram, (start + 63u) & ~63u);
    memory.write_u32(context + kEdramBase, start);
    ctx->r[2] = 0;
}

void sceVideocodecReleaseEDRAM(CpuContext* ctx) {
    if (!open(ctx)) return;
    release_edram(*ctx->mem, ctx->r[4]);
    ctx->r[2] = 0;
}

/// Fills what the decoder knows about a picture's time.
void write_timing(GuestMemory& memory, uint32_t address, uint32_t frame) {
    constexpr uint32_t kTimingBytes = 36;
    if (!guest_range_valid(&memory, address, kTimingBytes)) return;
    memory.write_u8(address, 2);
    memory.write_u32(address + 8, kTicksPerSecond);
    memory.write_u32(address + 16, kTicksPerSecond);
    memory.write_u32(address + 24, frame * 2);
    memory.write_u32(address + 28, 2);
    memory.write_u8(address + 32, 0);
    memory.write_u8(address + 33, 1);
}

void write_details(GuestMemory& memory, uint32_t address) {
    constexpr uint32_t kDetailBytes = 40;
    if (!guest_range_valid(&memory, address, kDetailBytes)) return;
    memory.write_u8(address, 1);
    memory.write_u8(address + 1, 0xFF);
    memory.write_u32(address + 4, 3);
    memory.write_u32(address + 8, 4);
    memory.write_u32(address + 12, 1);
    memory.write_u8(address + 16, 0);
    memory.write_u32(address + 20, 0x10000);
    memory.write_u32(address + 32, 4004);
    memory.write_u32(address + 36, 240000);
}

/// Writes a picture and the list of its eight parts. Three pictures stay valid at a time.
bool hand_out(GuestMemory& memory, uint32_t context, Decoder& decoder, const media::Picture& picture) {
    constexpr uint32_t kPictures = 3, kExtraBytes = 256, kListBytes = 44;
    const uint32_t list = memory.read_u32(context + kPlanes);
    if (!guest_range_valid(&memory, list, kListBytes)) return false;
    const uint32_t bytes = static_cast<uint32_t>((picture.width + 15) / 16 * ((picture.height + 15) / 16)) * 384u;
    Memory& held = g_memory[context];
    if (held.planes_bytes != bytes) {
        if (held.planes) sysmem::release(held.planes);
        held.planes = sysmem::allocate(kKernelPartition, sysmem::Placement::High, kExtraBytes + bytes * kPictures);
        held.planes_bytes = held.planes ? bytes : 0;
        if (!held.planes) return false;
        const std::vector<uint8_t> zeros(kExtraBytes, 0);
        memory.write_block(held.planes, zeros.data(), zeros.size());
    }
    const uint32_t target = held.planes + kExtraBytes + decoder.frames % kPictures * bytes;
    const auto parts = write_decoder_planes(memory, target, bytes, picture);
    for (uint32_t i = 0; i < parts.size(); ++i) memory.write_u32(list + i * 4, parts[i]);
    memory.write_u32(list + 32, 1);
    // Two blocks that the program can bring itself.
    if (memory.read_u32(list + 36) == 0) memory.write_u32(list + 36, held.planes);
    if (memory.read_u32(list + 40) == 0) memory.write_u32(list + 40, held.planes + 36);
    write_timing(memory, memory.read_u32(list + 36), decoder.frames);
    const uint32_t second = memory.read_u32(list + 40);
    if (guest_range_valid(&memory, second, 32)) {
        memory.write_u8(second, 0);
        memory.write_u32(second + 24, 0);
        memory.write_u32(second + 28, 0);
    }
    write_details(memory, memory.read_u32(context + kDetails));
    write_timing(memory, memory.read_u32(context + kSei), decoder.frames);
    return true;
}

/// (context, type): decodes the data of one picture. MPEG-4 is not done: the public notes do not
/// say what the PSP returns for it.
void sceVideocodecDecode(CpuContext* ctx) {
    constexpr uint32_t kInfoBytes = 40;
    if (!open(ctx) || ctx->r[5] != kAvc) return;
    GuestMemory& memory = *ctx->mem;
    const uint32_t context = ctx->r[4];
    const uint32_t data = memory.read_u32(context + kData), size = memory.read_u32(context + kDataBytes);
    const uint32_t info = memory.read_u32(context + kInfo);
    if (!guest_range_valid(&memory, data, size) || !guest_range_valid(&memory, info, kInfoBytes)) return;

    Decoder& decoder = g_decoders[context];
    std::vector<uint8_t> unit(size);
    if (size) memory.read_block(data, unit.data(), size);
    if (size) decoder.avc.decode(unit, decoder.pictures);
    bool has_picture = false;
    if (!decoder.pictures.empty()) {
        const media::Picture& picture = decoder.pictures.front();
        decoder.width = static_cast<uint32_t>(picture.width);
        decoder.height = static_cast<uint32_t>(picture.height);
        has_picture = hand_out(memory, context, decoder, picture);
        decoder.pictures.pop_front();
        if (has_picture) ++decoder.frames;
    }
    memory.write_u32(context + kStatus, 0);
    memory.write_u32(info + 8, decoder.width);
    memory.write_u32(info + 12, decoder.height);
    memory.write_u32(info + 28, 1);
    memory.write_u32(info + 32, has_picture ? 1 : 0);
    memory.write_u32(info + 36, has_picture ? 0 : 1);
    ctx->r[2] = 0;
    wait(ctx, kDecodeMicroseconds);
}

void sceVideocodecGetSEI(CpuContext* ctx) {
    if (!open(ctx)) return;
    const uint32_t sei = ctx->mem->read_u32(ctx->r[4] + kSei);
    if (guest_range_valid(ctx->mem, sei, 32)) ctx->mem->write_u32(sei + 28, 0);
    ctx->r[2] = 0;
}

void sceVideocodecStop(CpuContext* ctx) {
    if (!open(ctx)) return;
    g_decoders.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceVideocodecDelete(CpuContext* ctx) {
    if (!open(ctx)) return;
    g_decoders.erase(ctx->r[4]);
    Memory& held = g_memory[ctx->r[4]];
    if (held.planes) sysmem::release(held.planes);
    held.planes = held.planes_bytes = 0;
    ctx->r[2] = 0;
    wait(ctx, kDeleteMicroseconds);
}

/// (sizes and addresses): turns the decoder's eight parts into three plain planes for sceJpegCsc.
void sceVideocodec_D95C24D5(CpuContext* ctx) {
    constexpr uint32_t kBytes = 56, kWidest = 720, kHighest = 576;
    // Where the address of each part is: lines and columns are in another order than in the decoder's list.
    constexpr std::array<uint32_t, 8> kParts{12, 28, 16, 32, 20, 36, 24, 40};
    ctx->r[2] = kAvcInvalidValue;
    GuestMemory& memory = *ctx->mem;
    const uint32_t request = ctx->r[4];
    if (!guest_range_valid(&memory, request, kBytes)) return;
    const uint32_t width = memory.read_u32(request), height = memory.read_u32(request + 4);
    if (((width | height) & 15u) != 0 || width == 0 || height == 0 || width > kWidest || height > kHighest) return;
    std::array<uint32_t, 8> parts{};
    for (size_t i = 0; i < parts.size(); ++i) parts[i] = memory.read_u32(request + kParts[i]);
    const auto picture = read_decoder_parts(memory, width / 16, height / 16, parts);
    if (!picture) return;
    const std::array<const std::vector<uint8_t>*, 3> planes{&picture->y, &picture->cb, &picture->cr};
    for (uint32_t i = 0; i < planes.size(); ++i) {
        const uint32_t target = memory.read_u32(request + 44 + i * 4);
        if (!guest_range_valid(&memory, target, planes[i]->size())) return;
        memory.write_block(target, planes[i]->data(), planes[i]->size());
    }
    ctx->r[2] = 0;
}

/// No public description says what these do.
void not_done(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_videocodec(nid::NidRegistry& reg) {
    g_decoders.clear();
    g_memory.clear();
    reg.register_by_name("sceVideocodec", "sceVideocodecOpen", &sceVideocodecOpen, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecInit", &sceVideocodecInit, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetVersion", &sceVideocodecGetVersion, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetEDRAM", &sceVideocodecGetEDRAM, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecReleaseEDRAM", &sceVideocodecReleaseEDRAM, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecDecode", &sceVideocodecDecode, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetSEI", &sceVideocodecGetSEI, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecStop", &sceVideocodecStop, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecDelete", &sceVideocodecDelete, true);
    reg.register_handler("sceVideocodec", 0xD95C24D5u, "sceVideocodec_D95C24D5", &sceVideocodec_D95C24D5, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetFrameCrop", &not_done, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecScanHeader", &not_done, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecSetMemory", &not_done, true);
}

} // namespace anypsp::prx
