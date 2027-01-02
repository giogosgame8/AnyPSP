// Video playback (mpeg.prx): takes PSMF streams apart, and decodes H.264 pictures and ATRAC3plus sound.
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAtrac/atrac_codec.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "media/mpeg_stream.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kBadVersion = 0x80610002u;
constexpr uint32_t kNoMemory = 0x80610022u;
constexpr uint32_t kNoData = 0x80618001u;
constexpr uint32_t kAlreadyUsed = 0x80618005u;
constexpr uint32_t kNoMpeg = 0x80618009u; // also for memory that was not asked for
constexpr uint32_t kNoPicture = 0x806201FEu;
constexpr uint32_t kAvcDecodeFailed = 0x80628002u;
constexpr uint32_t kAtracDecodeFailed = 0x807F00FDu;

constexpr uint32_t kMemorySize = 0x10000u;
constexpr uint32_t kPacketSize = 2048;
constexpr uint32_t kPacketStorage = kPacketSize + 104;
constexpr uint32_t kAtracEsSize = 2112, kAtracOutputSize = 8192;
constexpr uint32_t kPcmEsSize = 320, kUserDataEsSize = 0xA0000u, kSubtitleEsSize = 0x19100u;
constexpr uint32_t kMaxWidth = 480, kMaxHeight = 272;

// About what a call takes on the PSP; other threads run meanwhile.
constexpr uint64_t kCreateMicroseconds = 1000, kDeleteMicroseconds = 40000;
constexpr uint64_t kGetMicroseconds = 100, kAvcMicroseconds = 5000, kAtracMicroseconds = 2000;

/// The ring buffer that programs keep in their own memory. All of its state is there.
struct Ring {
    enum Field : uint32_t {
        Total = 0, Read = 4, Written = 8, Used = 12, PacketSize = 16, Data = 20, Callback = 24, Argument = 28,
        DataEnd = 32, Semaphore = 36, Mpeg = 40, Gp = 44, Size = 48
    };
    GuestMemory& memory;
    uint32_t address;
    uint32_t get(Field field) const { return memory.read_u32(address + field); }
    void set(Field field, uint32_t value) const { memory.write_u32(address + field, value); }
};

/// An access unit as programs see it: two 64-bit times with the high word first, a buffer, a size.
struct Au {
    enum Field : uint32_t { ShownHigh = 0, ShownLow = 4, DecodedHigh = 8, DecodedLow = 12, Buffer = 16, DataSize = 20, Size = 24 };
    GuestMemory& memory;
    uint32_t address;
    uint32_t get(Field field) const { return memory.read_u32(address + field); }
    void set(Field field, uint32_t value) const { memory.write_u32(address + field, value); }
    void set_times(int64_t shown, int64_t decoded) const {
        set(ShownHigh, static_cast<uint32_t>(static_cast<uint64_t>(shown) >> 32));
        set(ShownLow, static_cast<uint32_t>(shown));
        set(DecodedHigh, static_cast<uint32_t>(static_cast<uint64_t>(decoded) >> 32));
        set(DecodedLow, static_cast<uint32_t>(decoded));
    }
};

/// Picture data by the address of its buffer, for programs that bring their own memory.
std::map<uint32_t, std::vector<uint8_t>> g_avc_data_at;

/// A stream that the program registered.
struct Stream {
    enum Mode : uint32_t { Skip = 1, OnlyMarked = 2 };
    media::StreamId id;
    uint32_t mode = 0; // whose data is not copied: all, or all without the lowest attribute
};

struct Mpeg {
    uint32_t base = 0;   // the memory the program gave it
    uint32_t handle = 0;
    uint32_t ring = 0;
    uint32_t frame_width = 0;
    uint32_t pixel_format = 3;
    std::map<uint32_t, Stream> streams; // by handle
    bool oldest_format = false;         // version 0012
    media::PacketStream packets;

    std::array<bool, 2> avc_buffer_used{};
    std::array<std::vector<uint8_t>, 2> avc_data; // the decoder's own memory on the PSP

    /// The picture data of an access unit's buffer. Null when that is neither a number from sceMpegMallocAvcEsBuf
    /// nor an address.
    std::vector<uint8_t>* avc_data_in(uint32_t buffer) {
        if (buffer >= 0x04000000u) return &g_avc_data_at[buffer];
        return buffer == 0 || buffer > avc_data.size() ? nullptr : &avc_data[buffer - 1];
    }
    media::AvcDecoder decoder;
    std::deque<media::Picture> pictures;
    std::optional<media::Picture> last_picture;
    uint32_t planes = 0; // guest memory for sceMpegAvcDecodeDetail2

    // Where the PSP has the decoder's own description of a picture.
    uint32_t context() const { return base + 0xB330; }
    uint32_t sizes() const { return base + 0xB3B0; }
    uint32_t list() const { return base + 0xB3F0; }
    uint32_t video() const { return base + 0xB4B0; }
    uint32_t unit() const { return base + 0xB540; } // our own choice

    std::unique_ptr<AtracCodec> atrac;
    int atrac_channels = 0;
};

std::map<uint32_t, std::unique_ptr<Mpeg>> g_mpegs; // by handle

void wait(CpuContext* ctx, uint64_t microseconds) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
}
void finish(CpuContext* ctx, uint32_t result, uint64_t microseconds) {
    wait(ctx, microseconds);
    ctx->r[2] = result;
}
bool valid(const CpuContext* ctx, uint32_t address, uint32_t size) {
    return guest_range_valid(ctx->mem, address, size);
}

uint32_t read_be32(const GuestMemory& memory, uint32_t address) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4; ++i) value = value << 8 | memory.read_u8(address + i);
    return value;
}

/// The object that the first argument points to. Sets the result when there is none.
Mpeg* find_mpeg(CpuContext* ctx) {
    if (valid(ctx, ctx->r[4], 4)) {
        const auto it = g_mpegs.find(ctx->mem->read_u32(ctx->r[4]));
        if (it != g_mpegs.end()) return it->second.get();
    }
    ctx->r[2] = kMpegInvalidValue;
    return nullptr;
}

/// The handles are places in the object's memory, as on the PSP.
constexpr uint32_t kObjectAlignment = 64, kFirstStream = 0x12C0, kStreamSize = 0x440, kMaxStreams = 32;

void sceMpegInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegFinish(CpuContext* ctx) {
    g_mpegs.clear();
    g_avc_data_at.clear();
    ctx->r[2] = 0;
}
void sceMpegQueryMemSize(CpuContext* ctx) { ctx->r[2] = kMemorySize; }

void sceMpegCreate(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], data = ctx->r[5], size = ctx->r[6], ring = ctx->r[7], width = ctx->r[8];
    if (static_cast<int32_t>(size) < static_cast<int32_t>(kMemorySize)) {
        ctx->r[2] = kNoMemory;
        return;
    }
    if (!valid(ctx, out, 4) || !valid(ctx, data, kMemorySize) || (ring && !valid(ctx, ring, Ring::Size))) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    GuestMemory& memory = *ctx->mem;
    auto mpeg = std::make_unique<Mpeg>();
    mpeg->base = data;
    mpeg->handle = (data + kObjectAlignment - 1) / kObjectAlignment * kObjectAlignment;
    mpeg->ring = ring;
    mpeg->frame_width = width;
    constexpr char kSignature[12] = {'L', 'I', 'B', 'M', 'P', 'E', 'G', '\0', '0', '0', '1', '\0'};
    memory.write_block(mpeg->handle, kSignature, sizeof(kSignature));
    memory.write_u32(mpeg->handle + 12, 0xFFFFFFFFu);
    memory.write_u32(mpeg->handle + 16, ring);
    memory.write_u32(mpeg->handle + 20, ring ? Ring{memory, ring}.get(Ring::DataEnd) : 0);
    memory.write_u32(out, mpeg->handle);
    const std::vector<uint8_t> zeros(mpeg->video() + 0x64 - mpeg->context(), 0);
    memory.write_block(mpeg->context(), zeros.data(), zeros.size());
    // The largest picture is 480 x 272. The recording video/mpeg/avcdetail shows the other numbers.
    constexpr std::array<std::pair<uint32_t, uint32_t>, 8> kContext{
        {{0x00, 0x05100601}, {0x04, 0x78}, {0x18, 0x3C2C}, {0x20, 0x15C00}, {0x3C, 4}, {0x40, 480}, {0x44, 272}, {0x48, 2}}};
    for (const auto& [offset, value] : kContext) memory.write_u32(mpeg->context() + offset, value);
    memory.write_u32(mpeg->context() + 0x10, mpeg->sizes());
    memory.write_u32(mpeg->context() + kAvcListOffset, mpeg->list());
    memory.write_u32(mpeg->context() + kAvcVideoOffset, mpeg->video());
    memory.write_u32(mpeg->handle + 0x6C0, mpeg->context());
    memory.write_u32(mpeg->handle + 0x6F0, mpeg->unit());
    if (ring) {
        const Ring fields{memory, ring};
        fields.set(Ring::Read, 0);
        fields.set(Ring::Written, 0);
        fields.set(Ring::Used, 0);
        fields.set(Ring::Mpeg, out);
    }
    g_mpegs[mpeg->handle] = std::move(mpeg);
    finish(ctx, 0, kCreateMicroseconds);
}

void sceMpegDelete(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    if (mpeg->ring && valid(ctx, mpeg->ring, Ring::Size)) Ring{*ctx->mem, mpeg->ring}.set(Ring::Mpeg, 0);
    if (mpeg->planes) sysmem::release(mpeg->planes);
    g_mpegs.erase(mpeg->handle);
    ctx->mem->write_u32(ctx->r[4], 0);
    finish(ctx, 0, kDeleteMicroseconds);
}

// ---- The file's header

void sceMpegQueryStreamOffset(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t header = ctx->r[5], out = ctx->r[6];
    ctx->r[2] = kMpegInvalidValue;
    if (!valid(ctx, header, 16) || !valid(ctx, out, 4)) return;
    GuestMemory& memory = *ctx->mem;
    memory.write_u32(out, 0);
    if (memory.read_u32(header) != media::kPsmfMagic) return;
    const uint8_t last_digit = memory.read_u8(header + 7);
    if (memory.read_u8(header + 4) != '0' || memory.read_u8(header + 5) != '0' || memory.read_u8(header + 6) != '1' ||
        last_digit < '2' || last_digit > '5') {
        ctx->r[2] = kBadVersion;
        return;
    }
    mpeg->oldest_format = last_digit == '2';
    const uint32_t offset = read_be32(memory, header + 8);
    if (offset == 0 || offset % kPacketSize != 0) return;
    memory.write_u32(out, offset);
    ctx->r[2] = 0;
}

void sceMpegQueryStreamSize(CpuContext* ctx) {
    const uint32_t header = ctx->r[4], out = ctx->r[5];
    ctx->r[2] = kMpegInvalidValue;
    if (!valid(ctx, header, 16) || !valid(ctx, out, 4)) return;
    GuestMemory& memory = *ctx->mem;
    const uint32_t size = read_be32(memory, header + 12);
    const bool good = memory.read_u32(header) == media::kPsmfMagic && size % kPacketSize == 0;
    memory.write_u32(out, good ? size : 0);
    if (good) ctx->r[2] = 0;
}

// ---- The ring buffer

void sceMpegRingbufferQueryMemSize(CpuContext* ctx) { ctx->r[2] = ctx->r[4] * kPacketStorage; }
void sceMpegRingbufferQueryPackNum(CpuContext* ctx) { ctx->r[2] = ctx->r[4] / kPacketStorage; }

void sceMpegRingbufferConstruct(CpuContext* ctx) {
    const uint32_t packets = ctx->r[5], data = ctx->r[6];
    // The product may overflow, as on the PSP.
    if (static_cast<int32_t>(ctx->r[7]) < static_cast<int32_t>(packets * kPacketStorage)) {
        ctx->r[2] = kNoMemory;
        return;
    }
    if (!valid(ctx, ctx->r[4], Ring::Size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const Ring ring{*ctx->mem, ctx->r[4]};
    ring.set(Ring::Total, packets);
    ring.set(Ring::Read, 0);
    ring.set(Ring::Written, 0);
    ring.set(Ring::Used, 0);
    ring.set(Ring::PacketSize, kPacketSize);
    ring.set(Ring::Data, data);
    ring.set(Ring::Callback, ctx->r[8]);
    ring.set(Ring::Argument, ctx->r[9]);
    ring.set(Ring::DataEnd, data + packets * kPacketSize);
    ring.set(Ring::Semaphore, 0);
    ring.set(Ring::Mpeg, 0);
    // Older versions of the library lack this field, and games keep their own data in its place.
    constexpr uint16_t kFirstWithGp = 0x0105;
    if (loaded_module_version("sceMpeg").value_or(kFirstWithGp) >= kFirstWithGp) ring.set(Ring::Gp, ctx->r[28]);
    ctx->r[2] = 0;
}
void sceMpegRingbufferDestruct(CpuContext* ctx) { ctx->r[2] = 0; }

/// Hands new packets of the ring buffer on. Their places stay taken until the packets are used up,
/// which only sceMpegRingbufferAvailableSize shows.
void read_packets(Mpeg& mpeg, const Ring& ring) {
    const uint32_t total = ring.get(Ring::Total);
    if (total == 0) return;
    uint32_t used = std::min(ring.get(Ring::Used), total), read = ring.get(Ring::Read) % total;
    for (; used > 0; --used) {
        mpeg.packets.add_packet({ring.memory.host_ptr(ring.get(Ring::Data) + read * kPacketSize, kPacketSize), kPacketSize});
        read = (read + 1) % total;
    }
    ring.set(Ring::Read, read);
    ring.set(Ring::Used, 0);
}
/// The object that a ring buffer belongs to.
Mpeg* find_owner(CpuContext* ctx, const Ring& ring) {
    const uint32_t out = ring.get(Ring::Mpeg);
    if (!valid(ctx, out, 4)) return nullptr;
    const auto it = g_mpegs.find(ctx->mem->read_u32(out));
    return it != g_mpegs.end() ? it->second.get() : nullptr;
}
uint32_t count_free_packets(CpuContext* ctx, const Ring& ring) {
    const Mpeg* const mpeg = find_owner(ctx, ring);
    const uint32_t total = ring.get(Ring::Total), taken = ring.get(Ring::Used) + (mpeg ? mpeg->packets.held_packets() : 0);
    return total - taken;
}

void sceMpegRingbufferAvailableSize(CpuContext* ctx) {
    if (!valid(ctx, ctx->r[4], Ring::Size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const Ring ring{*ctx->mem, ctx->r[4]};
    ctx->r[2] = ring.get(Ring::Mpeg) == 0 ? kNoMpeg : count_free_packets(ctx, ring);
}

void sceMpegRingbufferPut(CpuContext* ctx) {
    if (!valid(ctx, ctx->r[4], Ring::Size) || static_cast<int32_t>(ctx->r[5]) < 0 ||
        static_cast<int32_t>(ctx->r[6]) < 0) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const Ring ring{*ctx->mem, ctx->r[4]};
    const uint32_t total = ring.get(Ring::Total);
    const uint32_t available = count_free_packets(ctx, ring);
    const uint32_t free = available > total ? 0 : available;
    uint32_t remaining = std::min({ctx->r[5], ctx->r[6], free});
    uint32_t added = 0;
    // The program's function may read only a part, and is asked again for the rest.
    while (remaining > 0 && ring.get(Ring::Callback) != 0) {
        const uint32_t written = ring.get(Ring::Written);
        if (written >= total) break;
        const uint32_t count = std::min(remaining, total - written);
        const auto result = static_cast<int32_t>(
            call_guest_function(ctx, ring.get(Ring::Callback),
                                {ring.get(Ring::Data) + written * kPacketSize, count, ring.get(Ring::Argument)}).first);
        if (result <= 0) {
            if (result < 0 && added == 0) added = static_cast<uint32_t>(result);
            break;
        }
        const uint32_t got = std::min(static_cast<uint32_t>(result), count);
        ring.set(Ring::Written, (written + got) % total);
        ring.set(Ring::Used, ring.get(Ring::Used) + got);
        added += got;
        remaining -= got;
    }
    Mpeg* const mpeg = find_owner(ctx, ring);
    if (mpeg && !mpeg->streams.empty()) read_packets(*mpeg, ring);
    ctx->r[2] = added;
}

// ---- Streams and access units

void sceMpegRegistStream(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) {
        ctx->r[2] = 0;
        return;
    }
    const uint32_t type = ctx->r[5], channel = ctx->r[6];
    media::StreamId id;
    switch (type) {
    case 0: id = media::avc_stream(channel); break;
    case 2: id = media::pcm_stream(channel); break;
    case 3: id = media::user_stream(channel); break;
    case 5: id = media::subtitle_stream(channel); break;
    default: id = media::atrac_stream(channel); break;
    }
    uint32_t handle = mpeg->handle + kFirstStream;
    while (mpeg->streams.contains(handle)) handle += kStreamSize;
    if (mpeg->streams.size() >= kMaxStreams) {
        ctx->r[2] = 0;
        return;
    }
    mpeg->streams[handle] = {id};
    mpeg->packets.add_stream(id);
    ctx->r[2] = handle;
}

void sceMpegUnRegistStream(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const auto it = mpeg->streams.find(ctx->r[5]);
    if (it == mpeg->streams.end()) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const media::StreamId id = it->second.id;
    mpeg->streams.erase(it);
    const bool still_used = std::any_of(mpeg->streams.begin(), mpeg->streams.end(),
                                        [&](const auto& stream) { return stream.second.id == id; });
    if (!still_used) mpeg->packets.remove_stream(id);
    ctx->r[2] = 0;
}

void sceMpegMallocAvcEsBuf(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    ctx->r[2] = 0;
    if (!mpeg) return;
    for (uint32_t i = 0; i < mpeg->avc_buffer_used.size(); ++i) {
        if (mpeg->avc_buffer_used[i]) continue;
        mpeg->avc_buffer_used[i] = true;
        ctx->r[2] = i + 1;
        return;
    }
}
void sceMpegFreeAvcEsBuf(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t id = ctx->r[5];
    if (id == 0 || id > mpeg->avc_buffer_used.size()) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    mpeg->avc_buffer_used[id - 1] = false;
    ctx->r[2] = 0;
}

void query_es_size(CpuContext* ctx, uint32_t es_size, uint32_t output_size) {
    if (!find_mpeg(ctx)) return;
    if (!valid(ctx, ctx->r[5], 4) || !valid(ctx, ctx->r[6], 4)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    ctx->mem->write_u32(ctx->r[5], es_size);
    ctx->mem->write_u32(ctx->r[6], output_size);
    ctx->r[2] = 0;
}
void sceMpegQueryAtracEsSize(CpuContext* ctx) { query_es_size(ctx, kAtracEsSize, kAtracOutputSize); }
void sceMpegQueryPcmEsSize(CpuContext* ctx) { query_es_size(ctx, kPcmEsSize, kPcmEsSize); }
void sceMpegQueryUserdataEsSize(CpuContext* ctx) { query_es_size(ctx, kUserDataEsSize, kUserDataEsSize); }

void sceMpegInitAu(CpuContext* ctx) {
    if (!find_mpeg(ctx)) return;
    if (!valid(ctx, ctx->r[6], Au::Size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const Au au{*ctx->mem, ctx->r[6]};
    au.set_times(0, 0);
    au.set(Au::Buffer, ctx->r[5]);
    au.set(Au::DataSize, 0);
    ctx->r[2] = 0;
}

bool is_video(const Stream& stream) { return (stream.id.stream & 0xF0u) == 0xE0u; }

/// The parts of a subtitle: 1 and 2 are its times, 4 is the data, and 3 is what may come in front of that.
/// 0 when it has no such part. After JPCSP.
uint32_t find_subtitle_part(const GuestMemory& memory, uint32_t unit, uint32_t part) {
    constexpr uint32_t kFlags = 13, kFirst = 14, kSecond = 18, kExtraBytes = 64;
    if (!guest_range_valid(&memory, unit, kSecond + 6)) return 0;
    const uint8_t flags = memory.read_u8(unit + kFlags);
    const bool has_second = (flags & 2u) != 0, has_extra = (flags & 1u) != 0;
    const uint32_t rest = unit + (has_second ? kSecond : kFirst) + 6;
    switch (part) {
    case 1: return unit + kFirst;
    case 2: return has_second ? unit + kSecond : 0;
    case 3: return has_extra ? rest : 0;
    case 4: return has_extra ? rest + kExtraBytes : rest;
    case 5: return has_second ? unit - (memory.read_u8(rest - 2) << 8 | memory.read_u8(rest - 1)) : 0;
    case 8000: return rest;
    default: return 0;
    }
}
/// (subtitle, part)
void sceMpegQuerySubtitleAuPtr(CpuContext* ctx) { ctx->r[2] = find_subtitle_part(*ctx->mem, ctx->r[4], ctx->r[5]); }

enum class Unit { Video, Sound, UserData, Subtitle };

/// Shared by all calls that get an access unit: (mpeg, stream, au, attributes). For user data the last one is the
/// unit's header of eight bytes, and for subtitles the address of their data.
void get_access_unit(CpuContext* ctx, Unit kind) {
    const bool video = kind == Unit::Video;
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const auto stream = mpeg->streams.find(ctx->r[5]);
    ctx->r[2] = kMpegInvalidValue;
    if (stream == mpeg->streams.end() || is_video(stream->second) != video ||
        !valid(ctx, ctx->r[6], Au::Size) || !mpeg->ring || !valid(ctx, mpeg->ring, Ring::Size)) {
        return;
    }
    const Ring ring{*ctx->mem, mpeg->ring};
    const Au au{*ctx->mem, ctx->r[6]};
    read_packets(*mpeg, ring);
    auto unit = mpeg->packets.next(stream->second.id);
    mpeg->packets.take_used_packets();
    if (!unit) {
        ctx->r[2] = kNoData;
        return;
    }
    const uint32_t buffer = au.get(Au::Buffer), extra = ctx->r[7];
    const bool has_length = kind == Unit::UserData || kind == Unit::Subtitle;
    if (kind == Unit::UserData) {
        constexpr std::ptrdiff_t kHeader = 8;
        if (valid(ctx, extra, kHeader)) ctx->mem->write_block(extra, unit->data.data(), kHeader);
        unit->data.erase(unit->data.begin(), unit->data.begin() + kHeader);
    }
    const auto size = static_cast<uint32_t>(unit->data.size());
    if (video && mpeg->oldest_format && unit->ends_group) unit->attributes &= ~1u;
    // What is not wanted is used up all the same, and its times and size are given.
    const uint32_t mode = stream->second.mode;
    const bool too_large = has_length && size > (kind == Unit::UserData ? kUserDataEsSize : kSubtitleEsSize);
    const bool unmarked = video && (mode & Stream::OnlyMarked) && !(unit->attributes & 1u);
    const bool wanted = !(mode & Stream::Skip) && !unmarked && !too_large;
    if (wanted && video) {
        auto* const held = mpeg->avc_data_in(buffer);
        if (!held) return;
        *held = unit->data;
    } else if (wanted && size != 0) {
        if (!valid(ctx, buffer, size)) return;
        ctx->mem->write_block(buffer, unit->data.data(), size);
    }
    // Of these, only the first one in a packet has times, and the others leave them as they are.
    if (!has_length || unit->shown_at) au.set_times(unit->shown_at.value_or(-1), unit->decoded_at.value_or(-1));
    au.set(Au::DataSize, size);
    if (kind != Unit::UserData && valid(ctx, extra, 4)) {
        ctx->mem->write_u32(extra, kind == Unit::Subtitle ? find_subtitle_part(*ctx->mem, buffer, 4) : unit->attributes);
    }
    finish(ctx, 0, kGetMicroseconds);
}
void sceMpegGetAvcAu(CpuContext* ctx) { get_access_unit(ctx, Unit::Video); }
void sceMpegGetAtracAu(CpuContext* ctx) { get_access_unit(ctx, Unit::Sound); }
void sceMpegGetPcmAu(CpuContext* ctx) { get_access_unit(ctx, Unit::Sound); }
void sceMpegGetUserdataAu(CpuContext* ctx) { get_access_unit(ctx, Unit::UserData); }
void sceMpegGetSubtitleAu(CpuContext* ctx) { get_access_unit(ctx, Unit::Subtitle); }

/// The stream in $a1 of the object in $a0. Sets the result when one is missing.
struct Place {
    Mpeg* mpeg = nullptr;
    Stream* stream = nullptr;
};
Place find_stream(CpuContext* ctx, uint32_t handle) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return {};
    const auto stream = mpeg->streams.find(handle);
    if (stream != mpeg->streams.end()) return {mpeg, &stream->second};
    ctx->r[2] = kMpegInvalidValue;
    return {mpeg};
}

/// (mpeg, video stream, sound stream, packets*): how many packets the next video data is behind the next sound.
/// After JPCSP; the name is not known.
void sceMpeg_C2F02CDD(CpuContext* ctx) {
    const auto [mpeg, video] = find_stream(ctx, ctx->r[5]);
    if (!video) return;
    const Stream* const sound = find_stream(ctx, ctx->r[6]).stream;
    if (!sound) return;
    ctx->r[2] = kMpegInvalidValue;
    if (!valid(ctx, ctx->r[7], 4)) return;
    const auto video_packet = mpeg->packets.oldest_packet(video->id), sound_packet = mpeg->packets.oldest_packet(sound->id);
    ctx->r[2] = kNoData;
    if (!video_packet || !sound_packet) return;
    ctx->mem->write_u32(ctx->r[7], static_cast<uint32_t>(*video_packet - *sound_packet));
    ctx->r[2] = 0;
}

/// Data from another container: parameter sets apart, and pictures with a length in front of each part.
void sceMpegGetAvcNalAu(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t info = ctx->r[5];
    ctx->r[2] = kMpegInvalidValue;
    if (!valid(ctx, info, 32) || !valid(ctx, ctx->r[6], Au::Size)) return;
    GuestMemory& memory = *ctx->mem;
    const Au au{memory, ctx->r[6]};
    auto* const held = mpeg->avc_data_in(au.get(Au::Buffer));
    if (!held) return;
    std::vector<uint8_t> data;
    const auto append = [&](uint32_t address, uint32_t size) {
        if (size == 0 || !guest_range_valid(&memory, address, size)) return;
        data.insert(data.end(), {0, 0, 0, 1});
        const uint8_t* const bytes = memory.host_ptr(address, size);
        data.insert(data.end(), bytes, bytes + size);
    };
    constexpr uint32_t kWithParameterSets = 3;
    if (memory.read_u32(info + 28) == kWithParameterSets) {
        append(memory.read_u32(info), memory.read_u32(info + 4));
        append(memory.read_u32(info + 8), memory.read_u32(info + 12));
    }
    const uint32_t length_bytes = memory.read_u32(info + 16);
    uint32_t at = memory.read_u32(info + 20);
    uint32_t left = memory.read_u32(info + 24);
    if (length_bytes == 0 || length_bytes > 4 || !valid(ctx, at, left)) return;
    while (left > length_bytes) {
        uint32_t size = 0;
        for (uint32_t i = 0; i < length_bytes; ++i) size = size << 8 | memory.read_u8(at + i);
        at += length_bytes;
        left -= length_bytes;
        size = std::min(size, left);
        append(at, size);
        at += size;
        left -= size;
    }
    au.set(Au::DataSize, static_cast<uint32_t>(data.size()));
    *held = std::move(data);
    ctx->r[2] = 0;
}

void sceMpegFlushAllStream(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    mpeg->packets.clear();
    if (mpeg->ring && valid(ctx, mpeg->ring, Ring::Size)) {
        const Ring ring{*ctx->mem, mpeg->ring};
        ring.set(Ring::Read, 0);
        ring.set(Ring::Written, 0);
        ring.set(Ring::Used, 0);
    }
    ctx->r[2] = 0;
}
void sceMpegFlushStream(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const auto stream = mpeg->streams.find(ctx->r[5]);
    if (stream == mpeg->streams.end()) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    mpeg->packets.remove_stream(stream->second.id);
    mpeg->packets.add_stream(stream->second.id);
    mpeg->packets.take_used_packets();
    ctx->r[2] = 0;
}

/// (mpeg, stream, mode): `flag` or 0. Both PPSSPP and JPCSP have the first of them, JPCSP also the second.
void change_mode(CpuContext* ctx, uint32_t flag) {
    Stream* const stream = find_stream(ctx, ctx->r[5]).stream;
    if (!stream) return;
    const uint32_t mode = ctx->r[6];
    ctx->r[2] = kMpegInvalidValue;
    if (mode != 0 && mode != flag) return;
    stream->mode = (stream->mode & ~flag) | mode;
    ctx->r[2] = 0;
}
void sceMpegChangeGetAuMode(CpuContext* ctx) { change_mode(ctx, Stream::Skip); }
void sceMpegChangeGetAvcAuMode(CpuContext* ctx) { change_mode(ctx, Stream::OnlyMarked); }

// ---- Decoding

void sceMpegAvcDecodeMode(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    constexpr uint32_t kUnchanged = 0xFFFFFFFFu;
    ctx->r[2] = kMpegInvalidValue;
    if (!valid(ctx, ctx->r[5], 8)) return;
    const uint32_t format = ctx->mem->read_u32(ctx->r[5] + 4);
    if (format != kUnchanged) {
        if (format > 3) return;
        mpeg->pixel_format = format;
    }
    ctx->r[2] = 0;
}

/// Decodes the data of an access unit. The pictures that come out are appended to `mpeg.pictures`.
bool decode_avc(Mpeg& mpeg, const Au& au) {
    const uint32_t buffer = au.get(Au::Buffer);
    const auto* const held = mpeg.avc_data_in(buffer);
    if (au.get(Au::DataSize) == 0 || !held) return false;
    if (buffer == 1) {
        const auto packet = take_decoder_packet(au.get(Au::DataSize));
        if (!packet.empty()) mpeg.avc_data[0].assign(packet.begin(), packet.end());
    }
    const bool good = mpeg.decoder.decode(*held, mpeg.pictures);
    if (good) au.set(Au::DataSize, 0);
    return good;
}

/// Gives each decoded picture to `write`, together with the program's buffer for it: `buffers`
/// points to a list of addresses. Returns the number of pictures.
template <typename Write>
uint32_t hand_out_pictures(GuestMemory& memory, Mpeg& mpeg, uint32_t buffers, Write write) {
    uint32_t count = 0;
    while (!mpeg.pictures.empty()) {
        const uint32_t entry = buffers + count * 4;
        if (guest_range_valid(&memory, entry, 4)) write(memory.read_u32(entry), mpeg.pictures.front());
        mpeg.last_picture = std::move(mpeg.pictures.front());
        mpeg.pictures.pop_front();
        ++count;
    }
    return count;
}

uint32_t write_rgb_pictures(GuestMemory& memory, Mpeg& mpeg, uint32_t width, uint32_t buffers) {
    if (width == 0) width = mpeg.frame_width;
    return hand_out_pictures(memory, mpeg, buffers, [&](uint32_t address, const media::Picture& picture) {
        const PictureArea area{0, 0, static_cast<int>(std::min<uint32_t>(width, 0x7FFF)), picture.height};
        write_picture(memory, address, width, mpeg.pixel_format, picture, area);
    });
}

void sceMpegAvcDecode(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t au = ctx->r[5], width = ctx->r[6], buffers = ctx->r[7], status = ctx->r[8];
    if (!valid(ctx, au, Au::Size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const uint32_t unit_size = Au{*ctx->mem, au}.get(Au::DataSize);
    if (!decode_avc(*mpeg, {*ctx->mem, au})) {
        ctx->r[2] = kAvcDecodeFailed;
        return;
    }
    describe_avc_video(*ctx->mem, mpeg->context(), mpeg->decoder.timing());
    ctx->mem->write_u32(mpeg->context() + 0x28, unit_size);
    if (!mpeg->pictures.empty()) describe_avc_picture(*ctx->mem, mpeg->context(), 0, mpeg->pictures.front());
    const uint32_t count = write_rgb_pictures(*ctx->mem, *mpeg, width, buffers);
    if (valid(ctx, status, 4)) ctx->mem->write_u32(status, count);
    finish(ctx, 0, kAvcMicroseconds);
}
void sceMpegAvcDecodeStop(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    mpeg->decoder.finish(mpeg->pictures);
    const uint32_t status = ctx->r[7];
    const uint32_t count = write_rgb_pictures(*ctx->mem, *mpeg, ctx->r[5], ctx->r[6]);
    if (valid(ctx, status, 4)) ctx->mem->write_u32(status, count);
    ctx->r[2] = 0;
}
void sceMpegAvcDecodeFlush(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    mpeg->decoder.finish(mpeg->pictures);
    mpeg->pictures.clear();
    mpeg->last_picture.reset();
    finish(ctx, 0, kGetMicroseconds);
}

/// Describes picture number `index` of those that the last decoding call gave. AnyPSP only keeps the last one.
void describe_picture(CpuContext* ctx, uint32_t index, uint32_t out) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    // The library that games bring along writes nine words, and some keep other data right behind them.
    // The one of the system menu writes thirteen.
    const uint32_t size = module_loaded("mpeg_vsh") ? 52u : 36u;
    if (!valid(ctx, out, size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    ctx->mem->write_u32(out, 0);
    if (!mpeg->last_picture || index != 0) {
        ctx->r[2] = kNoPicture;
        return;
    }
    const media::Picture& picture = *mpeg->last_picture;
    ctx->mem->write_u32(out + 4, picture.key_frame ? 1u : 0u);
    ctx->mem->write_u32(out + 8, static_cast<uint32_t>(picture.width));
    ctx->mem->write_u32(out + 12, static_cast<uint32_t>(picture.height));
    for (uint32_t i = 16; i < size; i += 4) ctx->mem->write_u32(out + i, 0); // no borders
    ctx->mem->write_u32(out + 32, 1); // a picture came out
    if (size > 48) {
        ctx->mem->write_u32(out + 40, mpeg->video());
        ctx->mem->write_u32(out + 44, ctx->mem->read_u32(mpeg->list() + 0x24));
        ctx->mem->write_u32(out + 48, ctx->mem->read_u32(mpeg->list() + 0x28));
    }
    ctx->r[2] = 0;
}

/// (mpeg, address*): what is known about the last access unit. After the notes in JPCSP.
void sceMpegAvcDecodeGetDecodeSEI(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    if (!valid(ctx, ctx->r[5], 4)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    write_last_avc_unit(*ctx->mem, mpeg->unit());
    ctx->mem->write_u32(mpeg->context() + 0x50, mpeg->unit());
    ctx->mem->write_u32(ctx->r[5], mpeg->unit());
    ctx->r[2] = 0;
}

void sceMpegAvcDecodeDetail(CpuContext* ctx) { describe_picture(ctx, 0, ctx->r[5]); }
void sceMpegAvcDecodeDetailIndex(CpuContext* ctx) { describe_picture(ctx, ctx->r[5], ctx->r[6]); }

/// The decoder's own description of the last picture, for sceMpegBaseCscAvc.
void sceMpegAvcDecodeDetail2(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    if (!valid(ctx, ctx->r[5], 4)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    const uint32_t detail = mpeg->context(), sizes = mpeg->sizes(), planes = mpeg->list();
    GuestMemory& memory = *ctx->mem;
    if (mpeg->last_picture) {
        const media::Picture& picture = *mpeg->last_picture;
        memory.write_u32(sizes + 8, static_cast<uint32_t>(picture.width));
        memory.write_u32(sizes + 12, static_cast<uint32_t>(picture.height));
        memory.write_u32(sizes + 32, 1);
        constexpr uint32_t kPlaneMemory = (kMaxWidth + 32) * (kMaxHeight + 16) * 3 / 2, kKernelPartition = 1;
        if (!mpeg->planes) mpeg->planes = sysmem::allocate(kKernelPartition, sysmem::Placement::High, kPlaneMemory);
        if (mpeg->planes) {
            const auto buffers = write_decoder_planes(memory, mpeg->planes, kPlaneMemory, picture);
            for (uint32_t i = 0; i < buffers.size(); ++i) memory.write_u32(planes + i * 4, buffers[i]);
        }
    }
    memory.write_u32(ctx->r[5], detail);
    ctx->r[2] = 0;
}

void sceMpegAtracDecode(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t au_address = ctx->r[5], out = ctx->r[6];
    if (!valid(ctx, au_address, Au::Size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    GuestMemory& memory = *ctx->mem;
    const Au au{memory, au_address};
    const uint32_t data = au.get(Au::Buffer), size = au.get(Au::DataSize);
    constexpr uint32_t kHeader = 8;
    if (size <= kHeader || !valid(ctx, data, size) || !valid(ctx, out, kAtracOutputSize)) {
        finish(ctx, kAtracDecodeFailed, kGetMicroseconds);
        return;
    }
    const uint32_t frame_bytes = ((memory.read_u8(data + 2) & 3u) << 8 | memory.read_u8(data + 3)) * 8 + 8;
    const int channels = (memory.read_u8(data + 2) >> 2) & 7;
    std::vector<int16_t> samples;
    bool good = memory.read_u8(data) == 0x0F && memory.read_u8(data + 1) == 0xD0 && frame_bytes + kHeader <= size;
    if (good && (!mpeg->atrac || mpeg->atrac_channels != channels || mpeg->atrac->frame_bytes() != frame_bytes)) {
        mpeg->atrac = AtracCodec::create(true, channels, frame_bytes, false);
        mpeg->atrac_channels = channels;
    }
    good = good && mpeg->atrac &&
           mpeg->atrac->decode(memory.host_ptr(data + kHeader, frame_bytes), 2, samples) == AtracCodec::Status::Ok;
    if (!good) {
        finish(ctx, kAtracDecodeFailed, kGetMicroseconds);
        return;
    }
    memory.write_block(out, samples.data(), std::min<size_t>(samples.size() * 2, kAtracOutputSize));
    au.set(Au::DataSize, 0);
    finish(ctx, 0, kAtracMicroseconds);
}

// ---- Pictures that stay in YCbCr until the program converts them. The PSP does not document the
// layout of its buffers; here it is a header and the three planes one after another.

constexpr uint32_t kYcbcrHeader = 128, kYcbcrMagic = 0x43594E41u;

uint32_t ycbcr_size(uint32_t width, uint32_t height) { return (width / 2) * (height / 2) * 6 + kYcbcrHeader; }

void sceMpegAvcQueryYCbCrSize(CpuContext* ctx) {
    if (!find_mpeg(ctx)) return;
    const uint32_t mode = ctx->r[5], width = ctx->r[6], height = ctx->r[7], out = ctx->r[8];
    if (mode == 0 || mode > 2 || width % 16 != 0 || height % 16 != 0 || width == 0 || height == 0 ||
        width > kMaxWidth || height > kMaxHeight || !valid(ctx, out, 4)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    ctx->mem->write_u32(out, ycbcr_size(width, height));
    ctx->r[2] = 0;
}
void sceMpegAvcInitYCbCr(CpuContext* ctx) {
    if (!find_mpeg(ctx)) return;
    const uint32_t mode = ctx->r[5], width = ctx->r[6], height = ctx->r[7], buffer = ctx->r[8];
    if (width > kMaxWidth || height > kMaxHeight || !valid(ctx, buffer, ycbcr_size(width, height))) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    ctx->mem->write_u32(buffer, kYcbcrMagic);
    ctx->mem->write_u32(buffer + 4, mode);
    ctx->mem->write_u32(buffer + 8, width);
    ctx->mem->write_u32(buffer + 12, height);
    ctx->r[2] = 0;
}

void write_ycbcr(GuestMemory& memory, uint32_t buffer, const media::Picture& picture) {
    if (!guest_range_valid(&memory, buffer, kYcbcrHeader)) return;
    auto width = static_cast<uint32_t>(picture.width) & ~1u, height = static_cast<uint32_t>(picture.height) & ~1u;
    if (memory.read_u32(buffer) == kYcbcrMagic) { // do not write more than the program made room for
        width = std::min(width, memory.read_u32(buffer + 8));
        height = std::min(height, memory.read_u32(buffer + 12));
    }
    if (width == 0 || height == 0 || picture.chroma_width < picture.width / 2 ||
        !guest_range_valid(&memory, buffer, ycbcr_size(width, height))) {
        return;
    }
    memory.write_u32(buffer, kYcbcrMagic);
    memory.write_u32(buffer + 16, width);
    memory.write_u32(buffer + 20, height);
    uint8_t* out = memory.host_ptr(buffer + kYcbcrHeader, ycbcr_size(width, height) - kYcbcrHeader);
    const auto copy = [&](const std::vector<uint8_t>& plane, int stride, uint32_t w, uint32_t h) {
        for (uint32_t y = 0; y < h; ++y, out += w) std::memcpy(out, plane.data() + static_cast<size_t>(y) * stride, w);
    };
    copy(picture.y, picture.width, width, height);
    copy(picture.cb, picture.chroma_width, width / 2, height / 2);
    copy(picture.cr, picture.chroma_width, width / 2, height / 2);
}

std::optional<media::Picture> read_ycbcr(const GuestMemory& memory, uint32_t buffer) {
    if (!guest_range_valid(&memory, buffer, kYcbcrHeader) || memory.read_u32(buffer) != kYcbcrMagic) return std::nullopt;
    const uint32_t width = memory.read_u32(buffer + 16), height = memory.read_u32(buffer + 20);
    if (width == 0 || height == 0 || width > 4096 || height > 4096 ||
        !guest_range_valid(&memory, buffer, ycbcr_size(width, height))) {
        return std::nullopt;
    }
    media::Picture picture;
    picture.width = static_cast<int>(width);
    picture.height = static_cast<int>(height);
    picture.chroma_width = picture.width / 2;
    picture.chroma_height = picture.height / 2;
    const uint8_t* in = memory.host_ptr(buffer + kYcbcrHeader, ycbcr_size(width, height) - kYcbcrHeader);
    const size_t luma = static_cast<size_t>(width) * height;
    picture.y.assign(in, in + luma);
    picture.cb.assign(in + luma, in + luma + luma / 4);
    picture.cr.assign(in + luma + luma / 4, in + luma + luma / 2);
    return picture;
}

void sceMpegAvcDecodeYCbCr(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t au = ctx->r[5], buffers = ctx->r[6], status = ctx->r[7];
    if (!valid(ctx, au, Au::Size)) {
        ctx->r[2] = kMpegInvalidValue;
        return;
    }
    if (!decode_avc(*mpeg, {*ctx->mem, au})) {
        ctx->r[2] = kAvcDecodeFailed;
        return;
    }
    const uint32_t count =
        hand_out_pictures(*ctx->mem, *mpeg, buffers, [&](uint32_t address, const media::Picture& picture) {
            write_ycbcr(*ctx->mem, address, picture);
        });
    if (valid(ctx, status, 4)) ctx->mem->write_u32(status, count);
    finish(ctx, 0, kAvcMicroseconds);
}
void sceMpegAvcDecodeStopYCbCr(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t buffers = ctx->r[5], status = ctx->r[6];
    mpeg->decoder.finish(mpeg->pictures);
    const uint32_t count =
        hand_out_pictures(*ctx->mem, *mpeg, buffers, [&](uint32_t address, const media::Picture& picture) {
            write_ycbcr(*ctx->mem, address, picture);
        });
    if (valid(ctx, status, 4)) ctx->mem->write_u32(status, count);
    ctx->r[2] = 0;
}
void sceMpegAvcCsc(CpuContext* ctx) {
    Mpeg* const mpeg = find_mpeg(ctx);
    if (!mpeg) return;
    const uint32_t source = ctx->r[5], range = ctx->r[6], stride = ctx->r[7], target = ctx->r[8];
    const auto picture = read_ycbcr(*ctx->mem, source);
    ctx->r[2] = kMpegInvalidValue;
    if (!picture || !valid(ctx, range, 16)) return;
    PictureArea area;
    area.x = static_cast<int>(ctx->mem->read_u32(range));
    area.y = static_cast<int>(ctx->mem->read_u32(range + 4));
    area.width = static_cast<int>(ctx->mem->read_u32(range + 8));
    area.height = static_cast<int>(ctx->mem->read_u32(range + 12));
    if (area.x < 0 || area.y < 0 || area.width < 0 || area.height < 0) return;
    if (!write_picture(*ctx->mem, target, stride ? stride : mpeg->frame_width, mpeg->pixel_format, *picture, area)) {
        return;
    }
    finish(ctx, 0, kAtracMicroseconds);
}
void sceMpegAvcCopyYCbCr(CpuContext* ctx) {
    if (!find_mpeg(ctx)) return;
    const auto picture = read_ycbcr(*ctx->mem, ctx->r[6]);
    if (picture) write_ycbcr(*ctx->mem, ctx->r[5], *picture);
    ctx->r[2] = 0;
}
/// To plain planes, for programs that convert the colors themselves.
void sceMpegAvcConvertToYuv420(CpuContext* ctx) {
    if (!find_mpeg(ctx)) return;
    const uint32_t target = ctx->r[5];
    const auto picture = read_ycbcr(*ctx->mem, ctx->r[6]);
    ctx->r[2] = kMpegInvalidValue;
    if (!picture) return;
    const auto size = static_cast<uint32_t>(picture->y.size() + picture->cb.size() + picture->cr.size());
    if (!valid(ctx, target, size)) return;
    uint32_t at = target;
    for (const auto* plane : {&picture->y, &picture->cb, &picture->cr}) {
        ctx->mem->write_block(at, plane->data(), plane->size());
        at += static_cast<uint32_t>(plane->size());
    }
    ctx->r[2] = 0;
}

// ---- Memory that programs with their own container format borrow for the decoder

uint32_t g_decoder_memory = 0, g_decoder_memory_program = 0;
constexpr uint32_t kDecoderMemory = 0x4A000, kEsBuffer = 0x15C00;

/// The memory of an earlier program is gone.
uint32_t& decoder_memory() {
    if (std::exchange(g_decoder_memory_program, program_number()) != program_number()) g_decoder_memory = 0;
    return g_decoder_memory;
}

/// (1). The errors are those in JPCSP.
void sceMpegAvcResourceInit(CpuContext* ctx) {
    constexpr uint32_t kKernelPartition = 1;
    uint32_t& memory = decoder_memory();
    ctx->r[2] = ctx->r[4] != 1 ? kMpegInvalidValue : kAlreadyUsed;
    if (ctx->r[4] != 1 || memory) return;
    memory = sysmem::allocate(kKernelPartition, sysmem::Placement::High, kDecoderMemory + kEsBuffer);
    ctx->r[2] = memory ? 0 : kNoMemory;
}
void sceMpegAvcResourceFinish(CpuContext* ctx) {
    const uint32_t memory = std::exchange(decoder_memory(), 0u);
    if (memory) sysmem::release(memory);
    ctx->r[2] = memory ? 0 : kNoMpeg;
}
void sceMpegAvcResourceGetAvcDecTopAddr(CpuContext* ctx) { ctx->r[2] = decoder_memory(); }
void sceMpegAvcResourceGetAvcEsBuf(CpuContext* ctx) {
    ctx->r[2] = decoder_memory() ? decoder_memory() + kDecoderMemory : 0;
}

/// (mpeg, bytes for the data, bytes for the output)
void sceMpegQuerySubtitleEsSize(CpuContext* ctx) {
    constexpr uint32_t kOutputBytes = 0x2A300;
    if (!find_mpeg(ctx)) return;
    ctx->r[2] = kMpegInvalidValue;
    if (!valid(ctx, ctx->r[5], 4) || !valid(ctx, ctx->r[6], 4)) return;
    ctx->mem->write_u32(ctx->r[5], kSubtitleEsSize);
    ctx->mem->write_u32(ctx->r[6], kOutputBytes);
    ctx->r[2] = 0;
}

void not_done(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void store_avc_data(uint32_t buffer, std::vector<uint8_t> data) {
    for (auto& [handle, mpeg] : g_mpegs) {
        if (auto* const held = mpeg->avc_data_in(buffer)) *held = data;
    }
}

void register_sce_mpeg(nid::NidRegistry& reg) {
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInit, true);
    reg.register_by_name("sceMpeg", "sceMpegFinish", &sceMpegFinish, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryMemSize", &sceMpegQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegCreate", &sceMpegCreate, true);
    reg.register_by_name("sceMpeg", "sceMpegDelete", &sceMpegDelete, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryStreamOffset", &sceMpegQueryStreamOffset, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryStreamSize", &sceMpegQueryStreamSize, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferQueryMemSize", &sceMpegRingbufferQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferQueryPackNum", &sceMpegRingbufferQueryPackNum, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferConstruct", &sceMpegRingbufferConstruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferDestruct", &sceMpegRingbufferDestruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferAvailableSize", &sceMpegRingbufferAvailableSize, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferPut", &sceMpegRingbufferPut, true);
    reg.register_by_name("sceMpeg", "sceMpegRegistStream", &sceMpegRegistStream, true);
    reg.register_by_name("sceMpeg", "sceMpegUnRegistStream", &sceMpegUnRegistStream, true);
    reg.register_by_name("sceMpeg", "sceMpegMallocAvcEsBuf", &sceMpegMallocAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegFreeAvcEsBuf", &sceMpegFreeAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryAtracEsSize", &sceMpegQueryAtracEsSize, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryPcmEsSize", &sceMpegQueryPcmEsSize, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryUserdataEsSize", &sceMpegQueryUserdataEsSize, true);
    reg.register_by_name("sceMpeg", "sceMpegInitAu", &sceMpegInitAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcAu", &sceMpegGetAvcAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAtracAu", &sceMpegGetAtracAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetPcmAu", &sceMpegGetPcmAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetUserdataAu", &sceMpegGetUserdataAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcNalAu", &sceMpegGetAvcNalAu, true);
    reg.register_by_name("sceMpeg", "sceMpegFlushAllStream", &sceMpegFlushAllStream, true);
    reg.register_by_name("sceMpeg", "sceMpegFlushStream", &sceMpegFlushStream, true);
    reg.register_by_name("sceMpeg", "sceMpegChangeGetAuMode", &sceMpegChangeGetAuMode, true);
    reg.register_by_name("sceMpeg", "sceMpegChangeGetAvcAuMode", &sceMpegChangeGetAvcAuMode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeMode", &sceMpegAvcDecodeMode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecode", &sceMpegAvcDecode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeStop", &sceMpegAvcDecodeStop, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeFlush", &sceMpegAvcDecodeFlush, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeDetail", &sceMpegAvcDecodeDetail, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeDetail2", &sceMpegAvcDecodeDetail2, true);
    reg.register_by_name("sceMpeg", "sceMpegAtracDecode", &sceMpegAtracDecode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcQueryYCbCrSize", &sceMpegAvcQueryYCbCrSize, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcInitYCbCr", &sceMpegAvcInitYCbCr, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeYCbCr", &sceMpegAvcDecodeYCbCr, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeStopYCbCr", &sceMpegAvcDecodeStopYCbCr, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcCsc", &sceMpegAvcCsc, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcCopyYCbCr", &sceMpegAvcCopyYCbCr, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcConvertToYuv420", &sceMpegAvcConvertToYuv420, true);

    // Not done yet: they return 0 and do nothing, so that programs can go on.
    reg.register_by_name("sceMpeg", "sceMpegAvcCscInfo", &not_done, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcCscMode", &not_done, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeDetailIndex", &sceMpegAvcDecodeDetailIndex, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcResourceFinish", &sceMpegAvcResourceFinish, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcResourceGetAvcDecTopAddr", &sceMpegAvcResourceGetAvcDecTopAddr, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcResourceGetAvcEsBuf", &sceMpegAvcResourceGetAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcResourceInit", &sceMpegAvcResourceInit, true);
    reg.register_by_name("sceMpeg", "sceMpegCreateRingbuffer", &not_done, true);
    reg.register_by_name("sceMpeg", "sceMpegFlushAu", &not_done, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcEsAu", &not_done, true);
    reg.register_by_name("sceMpeg", "sceMpegNextAvcRpAu", &not_done, true);
    reg.register_handler("sceMpeg", 0x11CAB459u, "sceMpegQuerySubtitleEsSize", &sceMpegQuerySubtitleEsSize, true);
    reg.register_handler("sceMpeg", 0x42C679F6u, "sceMpegQueryMemSizeEx", &not_done, true);
    reg.register_handler("sceMpeg", 0x5AC68A41u, "sceMpeg_5AC68A41", &not_done, true);
    reg.register_handler("sceMpeg", 0x6F314410u, "sceMpegAvcDecodeGetDecodeSEI", &sceMpegAvcDecodeGetDecodeSEI, true);
    reg.register_handler("sceMpeg", 0x75E21135u, "sceMpegCreateEx", &not_done, true);
    reg.register_handler("sceMpeg", 0x988E9E12u, "sceMpegYCrCbToRgba", &not_done, true);
    reg.register_handler("sceMpeg", 0xAE693D0Bu, "sceMpegAvcDecodeGetFrameCrop", &not_done, true);
    reg.register_handler("sceMpeg", 0xB27711A8u, "sceMpeg_B27711A8", &not_done, true);
    reg.register_handler("sceMpeg", 0xC2F02CDDu, "sceMpeg_C2F02CDD", &sceMpeg_C2F02CDD, true);
    reg.register_handler("sceMpeg", 0xC345DED2u, "sceMpegQuerySubtitleAuPtr", &sceMpegQuerySubtitleAuPtr, true);
    reg.register_handler("sceMpeg", 0xD4DD6E75u, "sceMpegGetSubtitleAu", &sceMpegGetSubtitleAu, true);
    reg.register_handler("sceMpeg", 0xE49EB257u, "sceMpegAvcCscInfoInit", &not_done, true);
}

} // namespace anypsp::prx
