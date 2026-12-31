// sceVideocodec: decodes single H.264 pictures on the Media Engine, for programs that read video
// files themselves. sceMpeg has its own implementation. What the calls write follows the recording
// video/mpeg/avcdetail and the notes in JPCSP and PPSSPP.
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
constexpr uint32_t kInfoBytes = 40, kSei = 0x50, kEdramBase = 0x5C, kContextBytes = 0x60;

constexpr uint32_t kFailed = 0xFFFFFFFFu;
constexpr uint32_t kAvcInvalidValue = 0x806201FEu;
constexpr uint32_t kKernelPartition = 1;
constexpr uint32_t kDecodeFailed = 0x80628002u;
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
media::AvcUnit g_last_unit; // the PSP has one decoder, which all contexts share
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
    g_decoders.erase(ctx->r[4]);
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
    if (memory.read_u32(context + kEdramBase) != 0) { // it has some already
        ctx->r[2] = kAvcInvalidValue;
        return;
    }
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
    if (ctx->mem->read_u32(ctx->r[4] + kEdramBase) == 0) {
        ctx->r[2] = kAvcInvalidValue;
        return;
    }
    release_edram(*ctx->mem, ctx->r[4]);
    ctx->r[2] = 0;
}

void write_unit(GuestMemory& memory, uint32_t address, const media::AvcUnit& unit) {
    const std::vector<uint8_t> zeros(kAvcUnitBytes, 0);
    memory.write_block(address, zeros.data(), zeros.size());
    if (!unit.timed) return;
    memory.write_u32(address, unit.key ? 7 : 2);
    for (uint32_t i = 0; i < 2; ++i) {
        memory.write_u32(address + 0x08 + i * 8, unit.start[i].delay);
        memory.write_u32(address + 0x0C + i * 8, unit.start[i].offset);
    }
    memory.write_u32(address + 0x18, unit.decode);
    memory.write_u32(address + 0x1C, unit.show);
    // What the other three stand for is not known. They are the same for every picture of the recording.
    memory.write_u8(address + 0x20, static_cast<uint8_t>(unit.structure));
    memory.write_u8(address + 0x21, 1);
    memory.write_u32(address + 0x24, 0x00030100);
    memory.write_u32(address + 0x28, 1);
    memory.write_u32(address + 0x64, unit.buffering ? 1 : 0);
}

/// Writes a picture and entry `index` in the list of pictures. Four pictures stay valid at a time.
bool hand_out(GuestMemory& memory, uint32_t context, Decoder& decoder, const media::Picture& picture, uint32_t index) {
    constexpr uint32_t kPictures = kAvcMostPictures;
    const uint32_t list = memory.read_u32(context + kPlanes) + index * kAvcPictureBytes;
    if (!guest_range_valid(&memory, list, kAvcPictureBytes)) return false;
    const uint32_t bytes = static_cast<uint32_t>((picture.width + 15) / 16 * ((picture.height + 15) / 16)) * 384u;
    Memory& held = g_memory[context];
    if (held.planes_bytes != bytes) {
        if (held.planes) sysmem::release(held.planes);
        held.planes = sysmem::allocate(kKernelPartition, sysmem::Placement::High, bytes * kPictures);
        held.planes_bytes = held.planes ? bytes : 0;
        if (!held.planes) return false;
    }
    const uint32_t target = held.planes + decoder.frames % kPictures * bytes;
    const auto parts = write_decoder_planes(memory, target, bytes, picture);
    for (uint32_t i = 0; i < parts.size(); ++i) memory.write_u32(list + i * 4, parts[i]);
    describe_avc_picture(memory, context, index, picture);
    ++decoder.frames;
    return true;
}

/// Gives the program all pictures that are ready, and says how many.
void hand_out_all(GuestMemory& memory, uint32_t context, Decoder& decoder) {
    const uint32_t info = memory.read_u32(context + kInfo);
    uint32_t count = 0;
    for (; !decoder.pictures.empty(); decoder.pictures.pop_front()) {
        const media::Picture& picture = decoder.pictures.front();
        if (count >= kAvcMostPictures || !hand_out(memory, context, decoder, picture, count)) continue;
        decoder.width = static_cast<uint32_t>(picture.width);
        decoder.height = static_cast<uint32_t>(picture.height);
        ++count;
    }
    memory.write_u32(info + 8, decoder.width);
    memory.write_u32(info + 12, decoder.height);
    memory.write_u32(info + 28, 1);
    memory.write_u32(info + 32, count);
    memory.write_u32(info + 36, count ? 0 : 1);
}

/// (context, type): decodes the data of one picture. MPEG-4 is not done: the public notes do not
/// say what the PSP returns for it.
void sceVideocodecDecode(CpuContext* ctx) {
    if (!open(ctx) || ctx->r[5] != kAvc) return;
    GuestMemory& memory = *ctx->mem;
    const uint32_t context = ctx->r[4];
    const uint32_t data = memory.read_u32(context + kData), size = memory.read_u32(context + kDataBytes);
    const uint32_t info = memory.read_u32(context + kInfo);
    if (!guest_range_valid(&memory, data, size) || !guest_range_valid(&memory, info, kInfoBytes)) return;

    Decoder& decoder = g_decoders[context];
    std::vector<uint8_t> unit(size);
    if (size) memory.read_block(data, unit.data(), size);
    memory.write_u32(context + kStatus, 0);
    if (!decoder.avc.decode(unit, decoder.pictures)) { // also without data
        ctx->r[2] = kDecodeFailed;
        return;
    }
    describe_avc_video(memory, context, decoder.avc.timing());
    hand_out_all(memory, context, decoder);
    ctx->r[2] = 0;
    wait(ctx, kDecodeMicroseconds);
}

void sceVideocodecGetSEI(CpuContext* ctx) {
    if (!open(ctx)) return;
    const uint32_t sei = ctx->mem->read_u32(ctx->r[4] + kSei);
    if (!guest_range_valid(ctx->mem, sei, kAvcUnitBytes)) return;
    write_last_avc_unit(*ctx->mem, sei);
    ctx->r[2] = 0;
}

/// Gives out the pictures that wait for later ones.
void sceVideocodecStop(CpuContext* ctx) {
    if (!open(ctx)) return;
    GuestMemory& memory = *ctx->mem;
    const auto decoder = g_decoders.find(ctx->r[4]);
    if (decoder != g_decoders.end() && guest_range_valid(&memory, memory.read_u32(ctx->r[4] + kInfo), kInfoBytes)) {
        decoder->second.avc.finish(decoder->second.pictures);
        hand_out_all(memory, ctx->r[4], decoder->second);
    }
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

void describe_avc_video(GuestMemory& memory, uint32_t context, const media::AvcTiming& timing) {
    g_last_unit = timing.unit();
    // A program can bring one block with two parts for each entry of the list of pictures.
    const uint32_t units = memory.read_u32(context + kAvcUnitsOffset), list = memory.read_u32(context + kAvcListOffset);
    if (units != 0 && guest_range_valid(&memory, list, kAvcMostPictures * kAvcPictureBytes)) {
        for (uint32_t i = 0; i < kAvcMostPictures; ++i) {
            memory.write_u32(list + i * kAvcPictureBytes + 0x24, units + i * 2 * kAvcUnitBytes);
            memory.write_u32(list + i * kAvcPictureBytes + 0x28, units + (i * 2 + 1) * kAvcUnitBytes);
        }
    }
    constexpr uint32_t kBytes = 0x64;
    const uint32_t out = memory.read_u32(context + kAvcVideoOffset);
    if (!guest_range_valid(&memory, out, kBytes)) return;
    const media::AvcVideoInfo& video = timing.video();
    const auto byte = [&](uint32_t offset, auto value) { memory.write_u8(out + offset, static_cast<uint8_t>(value)); };
    byte(0x00, video.has_shape);
    byte(0x01, video.shape);
    memory.write_u32(out + 0x04, video.shape_width);
    memory.write_u32(out + 0x08, video.shape_height);
    byte(0x0C, video.has_border);
    byte(0x0D, video.border_unused);
    byte(0x0E, video.has_signal);
    byte(0x0F, video.signal);
    byte(0x10, video.full_range);
    byte(0x16, video.has_clock);
    memory.write_u32(out + 0x20, video.tick);
    memory.write_u32(out + 0x24, video.clock);
    byte(0x28, video.steady);
    byte(0x29, video.has_buffer[0]);
    byte(0x2A, video.has_buffer[1]);
    byte(0x2C, video.has_structure);
    byte(0x48, video.start_length);
    byte(0x49, video.decode_length);
    byte(0x4A, video.show_length);
    byte(0x4B, video.offset_length);
    for (uint32_t i = 0; i < 2; ++i) {
        const media::AvcVideoInfo::Buffer& buffer = video.buffers[i];
        const uint32_t start = 0x4C + i * 0x0C;
        byte(start, buffer.more_rates);
        byte(start + 1, buffer.rate_scale);
        byte(start + 2, buffer.size_scale);
        memory.write_u32(out + start + 4, buffer.rate);
        memory.write_u32(out + start + 8, buffer.size);
    }
}

void write_last_avc_unit(GuestMemory& memory, uint32_t address) { write_unit(memory, address, g_last_unit); }

void describe_avc_picture(GuestMemory& memory, uint32_t context, uint32_t index, const media::Picture& picture) {
    const uint32_t entry = memory.read_u32(context + kAvcListOffset) + index * kAvcPictureBytes;
    if (!guest_range_valid(&memory, entry, kAvcPictureBytes)) return;
    memory.write_u32(entry + 0x20, picture.key_frame ? 1u : 0u);
    // Only for programs that bring memory for it, see describe_avc_video().
    const uint32_t first = memory.read_u32(entry + 0x24), second = memory.read_u32(entry + 0x28);
    if (guest_range_valid(&memory, first, kAvcUnitBytes)) write_unit(memory, first, picture.unit);
    if (guest_range_valid(&memory, second, kAvcUnitBytes)) write_unit(memory, second, {});
}

void register_sce_videocodec(nid::NidRegistry& reg) {
    g_decoders.clear();
    g_last_unit = {};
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
