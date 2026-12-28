// sceAtrac3plus: plays ATRAC3 and ATRAC3plus tracks, from memory or streamed through a buffer.
// The rules were taken from what recordings of a PSP show. All state that programs can see is
// kept in guest memory only, because they also change it there.
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAtrac/atrac_codec.hpp"
#include "libs/prx/sceAtrac/atrac_context.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrBadData = 0x80630002u;
constexpr uint32_t kErrNoFreeId = 0x80630003u;
constexpr uint32_t kErrBadCodec = 0x80630004u;
constexpr uint32_t kErrBadId = 0x80630005u;
constexpr uint32_t kErrUnknownFormat = 0x80630006u;
constexpr uint32_t kErrWrongCodec = 0x80630007u;
constexpr uint32_t kErrBadHeader = 0x80630008u;
constexpr uint32_t kErrAllLoaded = 0x80630009u;
constexpr uint32_t kErrNoData = 0x80630010u;
constexpr uint32_t kErrSizeTooSmall = 0x80630011u;
constexpr uint32_t kErrSecondBufferNeeded = 0x80630012u;
constexpr uint32_t kErrBadReadSize = 0x80630013u;
constexpr uint32_t kErrBadSample = 0x80630015u;
constexpr uint32_t kErrBadFirstSize = 0x80630016u;
constexpr uint32_t kErrBadSecondSize = 0x80630017u;
constexpr uint32_t kErrTooMuchAdded = 0x80630018u;
constexpr uint32_t kErrNotMono = 0x80630019u;
constexpr uint32_t kErrNoLoop = 0x80630021u;
constexpr uint32_t kErrNoSecondBuffer = 0x80630022u;
constexpr uint32_t kErrBufferEmpty = 0x80630023u;
constexpr uint32_t kErrAllDecoded = 0x80630024u;
constexpr uint32_t kErrLowLevel = 0x80630031u;
constexpr uint32_t kErrUsedBySas = 0x80630040u;
constexpr uint32_t kErrBusy = 0x80000021u;
constexpr uint32_t kErrOutOfMemory = 0x80000022u;

constexpr uint32_t kCodecErrBadFrame = 0x20Bu;
constexpr int kSlots = 6;
constexpr uint64_t kDecodeMicroseconds = 2300;

struct Slot {
    bool plus = false;
    bool allocated = false;
    int output_channels = 2;
    std::unique_ptr<AtracCodec> codec;
};

struct Library {
    GuestMemory* memory = nullptr;
    uint32_t contexts = 0;
    std::vector<Slot> slots;
};
Library g_library;

/// Gives out ids: ATRAC3plus ones first, each taking the room of two ATRAC3 ones. Returns
/// whether all of them fitted.
bool set_id_counts(int at3, int plus) {
    g_library.slots.clear();
    int room = kSlots;
    for (; plus > 0 && room >= 2; --plus, room -= 2) g_library.slots.emplace_back().plus = true;
    for (; at3 > 0 && room >= 1; --at3, --room) g_library.slots.emplace_back();
    return at3 <= 0 && plus <= 0;
}

/// The ids and their contexts for the running program. False when there is no memory left.
bool prepare(CpuContext* ctx) {
    if (g_library.memory == ctx->mem) return true;
    g_library = {};
    const uint32_t address = sysmem::allocate(1u, sysmem::Placement::Low, kSlots * atrac::kContextBytes);
    if (address == 0u) return false;
    const std::array<uint8_t, kSlots * atrac::kContextBytes> zeros{};
    ctx->mem->write_block(address, zeros.data(), zeros.size());
    g_library.memory = ctx->mem;
    g_library.contexts = address;
    set_id_counts(2, 2);
    return true;
}

/// An id with its context while a call uses it. The context is written back by store().
struct Track {
    GuestMemory* mem = nullptr;
    uint32_t context = 0;
    Slot* slot = nullptr;
    AtracInfo info{};

    void load() { mem->read_block(context + atrac::kInfoOffset, &info, sizeof(info)); }
    void store() { mem->write_block(context + atrac::kInfoOffset, &info, sizeof(info)); }
    uint32_t codec_error() const { return mem->read_u32(context + atrac::kCodecErrorOffset); }
    void set_codec_error(uint32_t error) { mem->write_u32(context + atrac::kCodecErrorOffset, error); }

    uint32_t samples_per_frame() const {
        return info.codec == atrac::kCodecAt3Plus ? AtracCodec::kAtrac3PlusSamples : AtracCodec::kAtrac3Samples;
    }
    /// Samples by which the decoder's output lags.
    uint32_t delay() const { return info.codec == atrac::kCodecAt3Plus ? 0x170u : 0x45u; }
    bool streamed() const { return info.state >= atrac::kStreamed && info.state <= atrac::kStreamedLoopWithTail; }
    uint32_t whole_frames(uint32_t bytes) const { return bytes / info.frame_bytes * info.frame_bytes; }
    uint32_t frame_file_offset(uint32_t frame) const { return info.data_offset + frame * info.frame_bytes; }
    /// File offset after the frame with the end of the loop.
    uint32_t loop_limit() const { return frame_file_offset(info.loop_end / samples_per_frame() + 1u); }
    uint32_t tail_bytes() const {
        const uint32_t limit = loop_limit();
        return info.file_end > limit ? info.file_end - limit : 0u;
    }
    bool second_buffer_missing() const {
        return info.state == atrac::kStreamedLoopWithTail && (info.second_buffer == 0u || info.second_buffer_bytes == 0u) &&
               tail_bytes() != 0u;
    }
    uint32_t second_whole() const { return whole_frames(info.second_buffer_bytes); }
    /// Bytes of the file that are in the buffer when all of it is meant to fit.
    uint32_t loaded() const { return info.data_offset + info.stream_bytes; }
};

std::optional<Track> find(CpuContext* ctx, uint32_t id) {
    if (!prepare(ctx) || id >= g_library.slots.size() || !g_library.slots[id].allocated) return std::nullopt;
    Track track;
    track.mem = ctx->mem;
    track.context = g_library.contexts + id * atrac::kContextBytes;
    track.slot = &g_library.slots[id];
    track.load();
    return track;
}

uint32_t state_error(const AtracInfo& info) {
    switch (info.state) {
    case atrac::kNoData: return kErrNoData;
    case atrac::kLowLevel: return kErrLowLevel;
    case atrac::kForSas: return kErrUsedBySas;
    default: return info.frame_bytes == 0u ? kErrNoData : 0u;
    }
}

/// The track of the id in $a0. On an error that goes to $v0.
std::optional<Track> playable(CpuContext* ctx) {
    auto track = find(ctx, ctx->r[4]);
    const uint32_t error = track ? state_error(track->info) : kErrBadId;
    ctx->r[2] = error;
    return error == 0u ? std::move(track) : std::nullopt;
}

bool readable(GuestMemory* mem, uint32_t address, size_t size) {
    try {
        mem->host_ptr(address, size);
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}

void put(CpuContext* ctx, uint32_t address, uint32_t value) {
    if (address != 0u && readable(ctx->mem, address, 4u)) ctx->mem->write_u32(address, value);
}

/// Time the Media Engine takes for a frame. Other threads run meanwhile.
void wait_for_decoder(CpuContext* ctx) {
    const uint32_t result = ctx->r[2];
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, kDecodeMicroseconds);
    ctx->r[2] = result;
}

// Where frames are

struct Start {
    int32_t file_offset;
    uint8_t skip;
};

/// Where decoding has to start so that the frame of `position` sounds right.
Start start_for(const Track& track, uint32_t position) {
    const uint32_t samples = track.samples_per_frame();
    const int32_t frame = static_cast<int32_t>(position / samples);
    const int32_t skip = position % samples >= track.delay() ? 1 : 2;
    const int32_t first = std::max(frame - skip, 0);
    return {static_cast<int32_t>(track.info.data_offset) + first * track.info.frame_bytes,
            static_cast<uint8_t>(frame - first)};
}

/// The same for a jump the program asks for. The PSP differs near the start of the file: it can
/// ask for a frame before the first one, or skip a frame too many.
Start start_for_jump(const Track& track, uint32_t position) {
    const uint32_t samples = track.samples_per_frame();
    const int32_t frame = static_cast<int32_t>(position / samples);
    const int32_t skip = position % samples >= track.delay() ? 1 : 2;
    const int32_t first = skip == 1 ? frame - 1 : std::max(frame - 2, 0);
    return {static_cast<int32_t>(track.info.data_offset) + first * track.info.frame_bytes, static_cast<uint8_t>(skip)};
}

/// Address of the next frame, or 0 when it is not loaded.
uint32_t next_frame(const Track& track) {
    const AtracInfo& info = track.info;
    if (!track.streamed()) {
        const int64_t end = int64_t{static_cast<int32_t>(info.file_offset)} + info.frame_bytes;
        return end <= track.loaded() ? info.buffer + info.file_offset : 0u;
    }
    if (info.stream_bytes < info.frame_bytes) return 0u;
    return info.cur_buffer == 1u ? info.second_buffer + info.second_offset : info.buffer + info.stream_offset;
}

void advance_frame(Track& track) {
    AtracInfo& info = track.info;
    info.file_offset += info.frame_bytes;
    if (!track.streamed()) return;
    info.stream_bytes -= info.frame_bytes;
    if (info.cur_buffer == 1u) {
        info.second_offset += info.frame_bytes;
        if (info.second_offset + info.frame_bytes > info.second_buffer_bytes) {
            info.cur_buffer = 2;
            info.stream_offset = info.second_offset = 0;
        }
        return;
    }
    info.stream_offset += info.frame_bytes;
    if (info.stream_offset + info.frame_bytes > info.buffer_bytes) info.stream_offset = 0;
    const bool leaves_loop = info.loop_num == 0 || info.decode_pos > info.loop_end;
    if (info.state == atrac::kStreamedLoopWithTail && info.cur_buffer == 0u && leaves_loop &&
        static_cast<int32_t>(info.file_offset) >= static_cast<int32_t>(track.loop_limit())) {
        info.second_offset = 0;
        info.stream_bytes = track.second_whole();
        info.cur_buffer = info.stream_bytes != 0u ? 1 : 2;
        if (info.cur_buffer == 2u) info.stream_offset = 0;
    }
}

/// Decodes the next frame into `pcm` and moves on. Returns 0 or an error.
uint32_t decode_frame(Track& track, std::vector<int16_t>& pcm) {
    const uint32_t address = next_frame(track);
    if (address == 0u) return kErrBufferEmpty;
    if (!track.slot->codec || !readable(track.mem, address, track.info.frame_bytes)) return kErrBadData;
    const auto status = track.slot->codec->decode(track.mem->host_ptr(address, track.info.frame_bytes),
                                                  track.slot->output_channels, pcm);
    if (status != AtracCodec::Status::Ok) {
        track.set_codec_error(kCodecErrBadFrame);
        return kErrBadData;
    }
    track.set_codec_error(0u);
    advance_frame(track);
    return 0u;
}

/// Decodes the frames that are only needed for their overlap.
uint32_t skip_frames(Track& track) {
    std::vector<int16_t> unused;
    while (track.info.frames_to_skip != 0u) {
        if (const uint32_t error = decode_frame(track, unused)) return error;
        --track.info.frames_to_skip;
    }
    return 0u;
}

int32_t remaining_frames(const Track& track) {
    const AtracInfo& info = track.info;
    int64_t bytes = info.stream_bytes;
    if (info.state == atrac::kAllLoaded) return -1;
    if (info.state == atrac::kHalfway) {
        bytes = int64_t{track.loaded()} - static_cast<int32_t>(info.file_offset);
    } else {
        const int64_t loaded_to = int64_t{static_cast<int32_t>(info.file_offset)} + info.stream_bytes;
        if (info.state == atrac::kStreamed || info.cur_buffer != 0u) {
            if (loaded_to >= info.file_end) return -2;
        } else if (loaded_to > track.loop_limit() || info.loop_num == 0) {
            if (info.loop_num == 0 && loaded_to >= track.loop_limit()) return -3;
            // The frames before the loop's first one were loaded again, but are not heard.
            if (loaded_to > track.loop_limit())
                bytes -= int64_t{start_for(track, info.loop_start).skip} * info.frame_bytes;
        }
    }
    return static_cast<int32_t>(std::max<int64_t>(bytes / info.frame_bytes - info.frames_to_skip, 0));
}

/// Where the program has to put the next bytes of the file.
struct Refill {
    uint32_t buffer_offset = 0, bytes = 0, file_offset = 0;
};

Refill refill(const Track& track) {
    const AtracInfo& info = track.info;
    if (info.state == atrac::kAllLoaded) return {};
    if (info.state == atrac::kHalfway) return {track.loaded(), info.file_end - track.loaded(), track.loaded()};

    uint32_t file_offset = info.file_offset + info.stream_bytes;
    uint32_t file_limit = info.file_end;
    if (info.state != atrac::kStreamed && info.cur_buffer == 0u) {
        file_limit = track.loop_limit();
        // The last frames before the tail: the second buffer goes on from there.
        if (info.decode_pos > info.loop_end && info.state == atrac::kStreamedLoopWithTail) return {};
        if (file_offset >= file_limit) {
            const uint32_t loop_offset = static_cast<uint32_t>(start_for(track, info.loop_start).file_offset);
            if (loop_offset >= file_limit) return {};
            file_offset = loop_offset + (file_offset - file_limit) % (file_limit - loop_offset);
        }
    }
    if (file_offset >= file_limit) return {};

    uint32_t write, room;
    if (info.cur_buffer == 1u) {
        const uint32_t in_second = track.second_whole() - info.second_offset;
        write = info.stream_bytes > in_second ? info.stream_bytes - in_second : 0u;
        const uint32_t end = track.whole_frames(info.buffer_bytes);
        room = end > write ? end - write : 0u;
    } else {
        // Frames start at the same distance from each other up to the end of the buffer. What
        // comes after the last whole one continues at the beginning.
        const uint32_t end = info.stream_offset + track.whole_frames(info.buffer_bytes - info.stream_offset);
        write = info.stream_offset + info.stream_bytes;
        if (write >= end) {
            write -= end;
            room = info.stream_offset > write ? info.stream_offset - write : 0u;
        } else {
            room = end - write;
        }
    }
    return {write, std::min(room, file_limit - file_offset), file_offset};
}

// Loading

struct Format {
    AtracInfo info{};
    int frame_channels = 0;
    bool joint_stereo = false;
};

uint32_t le16(const std::vector<uint8_t>& data, size_t at) { return data[at] | (uint32_t{data[at + 1]} << 8); }
uint32_t le32(const std::vector<uint8_t>& data, size_t at) { return le16(data, at) | (le16(data, at + 2) << 16); }

/// Fills in the samples to play. `end` is the number of samples, `offset` those before the first.
uint32_t set_samples(AtracInfo& info, uint64_t end, uint32_t offset) {
    const bool plus = info.codec == atrac::kCodecAt3Plus;
    const uint32_t samples = plus ? AtracCodec::kAtrac3PlusSamples : AtracCodec::kAtrac3Samples;
    const uint32_t first = (offset != 0u ? offset : samples) + (plus ? 0x170u : 0x45u);
    const uint64_t total = uint64_t{(info.file_end - info.data_offset) / info.frame_bytes} * samples;
    if (end == 0u || end + first > total || end + first > INT32_MAX) return kErrBadHeader;
    info.first_sample = static_cast<int32_t>(first);
    info.end_sample = static_cast<uint32_t>(end) + first - 1u;
    return 0u;
}

uint32_t parse_riff(const std::vector<uint8_t>& data, Format& format) {
    if (data.size() < 12u || std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(&data[8], "WAVE", 4) != 0)
        return kErrUnknownFormat;
    AtracInfo& info = format.info;
    uint64_t end = 0;
    uint32_t offset = 0;
    bool has_end = false, has_loop = false;
    for (size_t at = 12; at + 8u <= data.size();) {
        const uint32_t size = le32(data, at + 4u);
        const size_t body = at + 8u;
        const size_t available = data.size() - body;
        if (std::memcmp(&data[at], "data", 4) == 0) {
            if (info.frame_bytes == 0u) return kErrUnknownFormat;
            info.data_offset = static_cast<uint32_t>(body);
            info.file_end = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{info.data_offset} + size, INT32_MAX));
            if (!has_end) {
                const uint32_t samples = info.codec == atrac::kCodecAt3Plus ? 2048u : 1024u;
                const uint64_t total = uint64_t{size / info.frame_bytes} * samples;
                const uint32_t before = samples + (info.codec == atrac::kCodecAt3Plus ? 0x170u : 0x45u);
                end = total > before ? total - before : 0u;
            }
            if (const uint32_t error = set_samples(info, end, offset)) return error;
            if (has_loop) {
                const uint32_t delay = info.codec == atrac::kCodecAt3Plus ? 0x170u : 0x45u;
                info.loop_start += delay;
                info.loop_end = std::min(info.loop_end + delay, info.end_sample);
                if (info.loop_start > info.loop_end) return kErrBadHeader;
            }
            return 0u;
        }
        if (size > available) return kErrSizeTooSmall;
        if (std::memcmp(&data[at], "fmt ", 4) == 0) {
            if (size < 16u) return kErrUnknownFormat;
            const uint32_t tag = le16(data, body);
            if (tag == 0x270u && size >= 32u) {
                info.codec = atrac::kCodecAt3;
                format.joint_stereo = le16(data, body + 24u) != 0u;
            } else if (tag == 0xFFFEu) {
                info.codec = atrac::kCodecAt3Plus;
            } else {
                return kErrUnknownFormat;
            }
            info.channels = static_cast<uint8_t>(le16(data, body + 2u));
            info.frame_bytes = static_cast<uint16_t>(le16(data, body + 12u));
            if (info.channels < 1u || info.channels > 2u || info.frame_bytes == 0u) return kErrUnknownFormat;
        } else if (std::memcmp(&data[at], "fact", 4) == 0 && size >= 4u) {
            end = le32(data, body);
            has_end = true;
            if (size >= 12u) offset = le32(data, body + 8u);
            else if (size >= 8u) offset = le32(data, body + 4u);
        } else if (std::memcmp(&data[at], "smpl", 4) == 0 && size >= 52u && le32(data, body + 28u) != 0u) {
            info.loop_start = le32(data, body + 44u) & INT32_MAX;
            info.loop_end = le32(data, body + 48u) & INT32_MAX;
            has_loop = info.loop_end != 0u;
            if (!has_loop) info.loop_start = 0u;
        }
        at = body + size + (size & 1u);
    }
    return kErrSizeTooSmall;
}

/// Sony's own container (OpenMG): an optional ID3 tag, then a header of 96 bytes.
uint32_t parse_aa3(const std::vector<uint8_t>& data, uint32_t file_size, Format& format) {
    size_t at = 0;
    if (data.size() >= 10u && (std::memcmp(data.data(), "ea3", 3) == 0 || std::memcmp(data.data(), "ID3", 3) == 0))
        at = 10u + ((size_t{data[6] & 0x7Fu} << 21) | (size_t{data[7] & 0x7Fu} << 14) | (size_t{data[8] & 0x7Fu} << 7) |
                    (data[9] & 0x7Fu));
    if (at + 96u > data.size()) return at != 0u ? kErrSizeTooSmall : kErrUnknownFormat;
    if (std::memcmp(&data[at], "EA3", 3) != 0) return kErrUnknownFormat;
    AtracInfo& info = format.info;
    const uint32_t params = (uint32_t{data[at + 33]} << 16) | (uint32_t{data[at + 34]} << 8) | data[at + 35];
    if (data[at + 32] == 0u) {
        info.codec = atrac::kCodecAt3;
        info.frame_bytes = static_cast<uint16_t>((params & 0x3FFu) * 8u);
        info.channels = 2;
        format.joint_stereo = (params & 0x20000u) != 0u;
    } else if (data[at + 32] == 1u) {
        info.codec = atrac::kCodecAt3Plus;
        info.frame_bytes = static_cast<uint16_t>((params & 0x3FFu) * 8u + 8u);
        info.channels = static_cast<uint8_t>((params >> 10) & 7u);
    } else {
        return kErrUnknownFormat;
    }
    info.data_offset = static_cast<uint32_t>(at + 96u);
    if (info.frame_bytes == 0u || info.channels < 1u || info.channels > 2u || file_size <= info.data_offset)
        return kErrUnknownFormat;
    info.file_end = std::min<uint32_t>(file_size, INT32_MAX);
    const uint32_t samples = info.codec == atrac::kCodecAt3Plus ? 2048u : 1024u;
    const uint32_t before = samples + (info.codec == atrac::kCodecAt3Plus ? 0x170u : 0x45u);
    const uint64_t total = uint64_t{(info.file_end - info.data_offset) / info.frame_bytes} * samples;
    return set_samples(info, total > before ? total - before : 0u, 0u);
}

struct Source {
    uint32_t buffer = 0, loaded = 0, buffer_bytes = 0;
    bool aa3 = false;
    uint32_t file_size = 0; ///< for AA3 only
    bool mono_output = false;
};

uint32_t parse(CpuContext* ctx, const Source& source, Format& format) {
    if (source.loaded > source.buffer_bytes) return kErrBadReadSize;
    if (source.loaded == 0u) return kErrSizeTooSmall;
    if (!readable(ctx->mem, source.buffer, source.loaded)) return kErrUnknownFormat;
    std::vector<uint8_t> header(std::min(source.loaded, 0x10000u));
    ctx->mem->read_block(source.buffer, header.data(), header.size());
    const uint32_t error = source.aa3 ? parse_aa3(header, source.file_size, format) : parse_riff(header, format);
    if (error != 0u) return error;
    const bool plus = format.info.codec == atrac::kCodecAt3Plus;
    // Frames this small only have room for one channel, whatever the header says.
    const bool one_channel = !plus && !format.joint_stereo && format.info.frame_bytes <= 0xC0u;
    format.frame_channels = one_channel ? 1 : format.info.channels;
    if (source.mono_output && format.info.channels != 1u) return kErrNotMono;
    return 0u;
}

/// Starts a track on an id that has been given out.
uint32_t start_track(CpuContext* ctx, uint32_t id, const Source& source, Format& format) {
    Track track;
    track.mem = ctx->mem;
    track.context = g_library.contexts + id * atrac::kContextBytes;
    track.slot = &g_library.slots[id];
    track.info = format.info;
    AtracInfo& info = track.info;
    const bool plus = info.codec == atrac::kCodecAt3Plus;
    if (track.slot->plus != plus) return kErrWrongCodec;
    auto codec = AtracCodec::create(plus, format.frame_channels, info.frame_bytes, format.joint_stereo);
    if (!codec) return kErrUnknownFormat;

    // The size of a second buffer stays from the track before, as on the PSP.
    info.second_buffer_bytes = ctx->mem->read_u32(track.context + atrac::kInfoOffset +
                                                  static_cast<uint32_t>(offsetof(AtracInfo, second_buffer_bytes)));
    info.atrac_id = id;
    info.buffer = source.buffer;
    info.buffer_bytes = source.buffer_bytes;
    info.decode_pos = static_cast<uint32_t>(info.first_sample);
    const Start start = start_for(track, info.decode_pos);
    info.file_offset = static_cast<uint32_t>(start.file_offset);
    info.frames_to_skip = start.skip;
    const uint32_t needed = info.file_offset + start.skip * info.frame_bytes;
    if (source.loaded < needed || source.loaded < info.data_offset) return kErrSizeTooSmall;
    if (source.loaded >= info.file_end) info.state = atrac::kAllLoaded;
    else if (source.buffer_bytes >= info.file_end) info.state = atrac::kHalfway;
    else if (info.loop_end == 0u) info.state = atrac::kStreamed;
    else info.state = info.loop_end >= info.end_sample ? atrac::kStreamedLoopToEnd : atrac::kStreamedLoopWithTail;

    if (track.streamed()) {
        info.stream_offset = info.file_offset;
        info.stream_bytes = source.loaded - info.file_offset;
    } else {
        info.stream_offset = info.data_offset;
        info.stream_bytes = std::min(source.loaded, info.file_end) - info.data_offset;
    }

    track.slot->codec = std::move(codec);
    track.slot->output_channels = source.mono_output ? 1 : 2;
    track.set_codec_error(0u);
    if (const uint32_t error = skip_frames(track)) {
        track.slot->codec.reset();
        return error;
    }
    if (track.streamed()) {
        // The part of a frame at the end of the buffer goes on at its beginning.
        const uint32_t end = info.data_offset + track.whole_frames(info.buffer_bytes - info.data_offset);
        std::vector<uint8_t> rest(info.buffer_bytes - end);
        if (!rest.empty() && readable(ctx->mem, info.buffer + end, rest.size())) {
            ctx->mem->read_block(info.buffer + end, rest.data(), rest.size());
            ctx->mem->write_block(info.buffer, rest.data(), rest.size());
        }
    }
    track.store();
    return 0u;
}

uint32_t take_id(CpuContext* ctx, bool plus) {
    for (uint32_t id = 0; id < g_library.slots.size(); ++id) {
        Slot& slot = g_library.slots[id];
        if (slot.allocated || slot.plus != plus) continue;
        slot.allocated = true;
        slot.output_channels = 2;
        slot.codec.reset();
        Track track;
        track.mem = ctx->mem;
        track.context = g_library.contexts + id * atrac::kContextBytes;
        track.load();
        track.info.state = atrac::kNoData;
        track.info.atrac_id = id;
        track.set_codec_error(0u);
        track.store();
        return id;
    }
    return kErrNoFreeId;
}

void give_back(CpuContext* ctx, uint32_t id) {
    Slot& slot = g_library.slots[id];
    slot.allocated = false;
    slot.codec.reset();
    ctx->mem->write_u8(g_library.contexts + id * atrac::kContextBytes + atrac::kInfoOffset +
                           static_cast<uint32_t>(offsetof(AtracInfo, state)),
                       0u);
}

void set_on_id(CpuContext* ctx, const Source& source) {
    const uint32_t id = ctx->r[4];
    if (!find(ctx, id)) {
        ctx->r[2] = kErrBadId;
        return;
    }
    Format format;
    ctx->r[2] = parse(ctx, source, format);
    if (ctx->r[2] == 0u) ctx->r[2] = start_track(ctx, id, source, format);
    if (ctx->r[2] == 0u) wait_for_decoder(ctx);
}

void set_on_new_id(CpuContext* ctx, const Source& source) {
    if (!prepare(ctx)) {
        ctx->r[2] = kErrNoFreeId;
        return;
    }
    Format format;
    ctx->r[2] = parse(ctx, source, format);
    if (ctx->r[2] != 0u) return;
    const uint32_t id = take_id(ctx, format.info.codec == atrac::kCodecAt3Plus);
    ctx->r[2] = id;
    if (id == kErrNoFreeId) return;
    if (const uint32_t error = start_track(ctx, id, source, format)) {
        give_back(ctx, id);
        ctx->r[2] = error;
        if (error == kErrBadData) wait_for_decoder(ctx);
        return;
    }
    wait_for_decoder(ctx);
}

void sceAtracSetData(CpuContext* ctx) { set_on_id(ctx, {ctx->r[5], ctx->r[6], ctx->r[6]}); }
void sceAtracSetHalfwayBuffer(CpuContext* ctx) { set_on_id(ctx, {ctx->r[5], ctx->r[6], ctx->r[7]}); }
void sceAtracSetMOutData(CpuContext* ctx) { set_on_id(ctx, {ctx->r[5], ctx->r[6], ctx->r[6], false, 0u, true}); }
void sceAtracSetMOutHalfwayBuffer(CpuContext* ctx) {
    set_on_id(ctx, {ctx->r[5], ctx->r[6], ctx->r[7], false, 0u, true});
}
void sceAtracSetDataAndGetID(CpuContext* ctx) { set_on_new_id(ctx, {ctx->r[4], ctx->r[5], ctx->r[5]}); }
void sceAtracSetHalfwayBufferAndGetID(CpuContext* ctx) { set_on_new_id(ctx, {ctx->r[4], ctx->r[5], ctx->r[6]}); }
void sceAtracSetMOutDataAndGetID(CpuContext* ctx) {
    set_on_new_id(ctx, {ctx->r[4], ctx->r[5], ctx->r[5], false, 0u, true});
}
void sceAtracSetMOutHalfwayBufferAndGetID(CpuContext* ctx) {
    set_on_new_id(ctx, {ctx->r[4], ctx->r[5], ctx->r[6], false, 0u, true});
}
void sceAtracSetAA3DataAndGetID(CpuContext* ctx) {
    set_on_new_id(ctx, {ctx->r[4], ctx->r[5], ctx->r[5], true, ctx->r[6]});
}
void sceAtracSetAA3HalfwayBufferAndGetID(CpuContext* ctx) {
    set_on_new_id(ctx, {ctx->r[4], ctx->r[5], ctx->r[6], true, ctx->r[7]});
}

// Ids

void sceAtracReinit(CpuContext* ctx) {
    const int at3 = static_cast<int32_t>(ctx->r[4]), plus = static_cast<int32_t>(ctx->r[5]);
    if (!prepare(ctx)) {
        ctx->r[2] = kErrOutOfMemory;
        return;
    }
    const auto& slots = g_library.slots;
    if (std::any_of(slots.begin(), slots.end(), [](const Slot& slot) { return slot.allocated; })) {
        ctx->r[2] = kErrBusy;
        return;
    }
    ctx->r[2] = set_id_counts(at3, plus) ? 0u : kErrOutOfMemory;
    if (at3 == 0 && plus == 0) wait_for_decoder(ctx);
}

void sceAtracGetAtracID(CpuContext* ctx) {
    const uint32_t codec = ctx->r[4];
    if (codec != atrac::kCodecAt3 && codec != atrac::kCodecAt3Plus) ctx->r[2] = kErrBadCodec;
    else ctx->r[2] = prepare(ctx) ? take_id(ctx, codec == atrac::kCodecAt3Plus) : kErrNoFreeId;
}

void sceAtracReleaseAtracID(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    const auto track = find(ctx, id);
    // sceSasCore still plays it.
    if (!track || track->info.state == atrac::kForSas) {
        ctx->r[2] = kErrBadId;
        return;
    }
    give_back(ctx, id);
    ctx->r[2] = 0u;
}

void get_context_address(CpuContext* ctx) {
    const auto track = find(ctx, ctx->r[4]);
    ctx->r[2] = track ? track->context : 0u;
}

// Playing

void sceAtracDecodeData(CpuContext* ctx) {
    const uint32_t output = ctx->r[5], count_out = ctx->r[6], end_out = ctx->r[7], remain_out = ctx->r[8];
    auto track = playable(ctx);
    if (!track) return;
    if (track->second_buffer_missing()) {
        ctx->r[2] = kErrSecondBufferNeeded;
        return;
    }
    AtracInfo& info = track->info;
    uint32_t count = 0, error = 0;
    bool ended = false;
    if (info.decode_pos > info.end_sample) {
        error = kErrAllDecoded;
        ended = true;
    } else {
        std::vector<int16_t> pcm;
        error = skip_frames(*track);
        if (error == 0u) error = decode_frame(*track, pcm);
        if (error == 0u) {
            const uint32_t samples = track->samples_per_frame();
            const uint32_t channels = static_cast<uint32_t>(track->slot->output_channels);
            const uint32_t skipped = info.decode_pos % samples;
            count = std::min(samples - skipped, info.end_sample + 1u - info.decode_pos);
            const size_t bytes = size_t{count} * channels * sizeof(int16_t);
            if (output != 0u && readable(ctx->mem, output, bytes))
                ctx->mem->write_block(output, pcm.data() + size_t{skipped} * channels, bytes);
            const bool in_loop = info.loop_end != 0u && info.decode_pos <= info.loop_end;
            info.decode_pos += count;
            if (in_loop && info.decode_pos > info.loop_end && info.loop_num != 0) {
                if (info.loop_num > 0) --info.loop_num;
                info.decode_pos = info.loop_start;
                const Start start = start_for(*track, info.loop_start);
                info.file_offset = static_cast<uint32_t>(start.file_offset);
                info.frames_to_skip = start.skip;
                track->slot->codec->flush();
            }
            ended = info.decode_pos > info.end_sample;
        }
    }
    track->store();
    put(ctx, count_out, count);
    put(ctx, end_out, ended ? 1u : 0u);
    put(ctx, remain_out, static_cast<uint32_t>(remaining_frames(*track)));
    ctx->r[2] = error;
    if (error == 0u || error == kErrBadData) wait_for_decoder(ctx);
}

void sceAtracGetRemainFrame(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (track) put(ctx, ctx->r[5], static_cast<uint32_t>(remaining_frames(*track)));
}

void sceAtracGetStreamDataInfo(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const Refill next = refill(*track);
    put(ctx, ctx->r[5], track->info.buffer + next.buffer_offset);
    put(ctx, ctx->r[6], next.bytes);
    put(ctx, ctx->r[7], next.file_offset);
}

void sceAtracAddStreamData(CpuContext* ctx) {
    const uint32_t bytes = ctx->r[5];
    auto track = playable(ctx);
    if (!track) {
        if (ctx->r[2] == kErrNoData) ctx->r[2] = kErrBadId;
        return;
    }
    AtracInfo& info = track->info;
    if (info.state == atrac::kAllLoaded) {
        ctx->r[2] = kErrAllLoaded;
        return;
    }
    if (bytes > refill(*track).bytes) {
        ctx->r[2] = kErrTooMuchAdded;
        return;
    }
    info.stream_bytes += bytes;
    if (info.state == atrac::kHalfway && track->loaded() >= info.file_end) info.state = atrac::kAllLoaded;
    track->store();
}

// Jumping

/// What has to be loaded before playing from another position.
struct JumpData {
    Refill first;
    uint32_t minimum = 0;
};

JumpData data_for_jump(const Track& track, uint32_t position) {
    const AtracInfo& info = track.info;
    if (info.state == atrac::kAllLoaded) return {};
    const int64_t end = info.file_end;
    const Start start = start_for_jump(track, position);
    if (info.state == atrac::kHalfway) {
        const Refill rest = refill(track);
        const int64_t needed =
            std::min<int64_t>(track.frame_file_offset(position / track.samples_per_frame() + 1u), end) - track.loaded();
        return {rest, static_cast<uint32_t>(std::max<int64_t>(needed, 0))};
    }
    const int64_t room = track.whole_frames(info.buffer_bytes);
    int64_t from = start.file_offset;
    int64_t needed = from + (start.skip + 1) * info.frame_bytes;
    int64_t limit = end;
    if (info.state == atrac::kStreamedLoopWithTail) {
        const int64_t loop_limit = track.loop_limit();
        const int64_t second_end = loop_limit + track.second_whole();
        if (from < loop_limit) limit = loop_limit;
        else from = std::max(from, second_end);
    }
    if (from >= limit) return {};
    needed = std::min(needed, limit);
    return {{0u, static_cast<uint32_t>(std::min(room, limit - from)), static_cast<uint32_t>(from)},
            static_cast<uint32_t>(std::max<int64_t>(needed - from, 0))};
}

/// Checks a sample number from the program and turns it into a position.
uint32_t jump_position(const Track& track, uint32_t sample, uint32_t& position) {
    if (track.second_buffer_missing()) return kErrSecondBufferNeeded;
    position = sample + static_cast<uint32_t>(track.info.first_sample);
    return position > track.info.end_sample ? kErrBadSample : 0u;
}

void sceAtracGetBufferInfoForResetting(CpuContext* ctx) {
    auto track = playable(ctx);
    if (!track) return;
    uint32_t position = 0;
    ctx->r[2] = jump_position(*track, ctx->r[5], position);
    if (ctx->r[2] != 0u) return;
    const JumpData data = data_for_jump(*track, position);
    const uint32_t buffer = track->info.buffer;
    const std::array<uint32_t, 8> out{buffer + data.first.buffer_offset, data.first.bytes, data.minimum,
                                      data.first.file_offset, buffer, 0u, 0u, 0u};
    if (ctx->r[6] != 0u && readable(ctx->mem, ctx->r[6], sizeof(out)))
        ctx->mem->write_block(ctx->r[6], out.data(), sizeof(out));
    // After a jump to damaged data, the PSP tries that data again here.
    if (track->info.frames_to_skip != 0u && track->codec_error() != 0u) {
        ctx->r[2] = skip_frames(*track);
        track->store();
    }
}

void sceAtracResetPlayPosition(CpuContext* ctx) {
    const uint32_t first = ctx->r[6], second = ctx->r[7];
    auto track = playable(ctx);
    if (!track) return;
    uint32_t position = 0;
    ctx->r[2] = jump_position(*track, ctx->r[5], position);
    if (ctx->r[2] != 0u) return;
    const JumpData data = data_for_jump(*track, position);
    if (first < data.minimum || first > data.first.bytes) {
        ctx->r[2] = kErrBadFirstSize;
        return;
    }
    if (second != 0u) {
        ctx->r[2] = kErrBadSecondSize;
        return;
    }

    AtracInfo& info = track->info;
    const Start start = start_for_jump(*track, position);
    info.decode_pos = position;
    info.file_offset = static_cast<uint32_t>(start.file_offset);
    info.frames_to_skip = start.skip;
    if (!track->streamed()) {
        info.stream_bytes += first;
        if (track->loaded() >= info.file_end) info.state = atrac::kAllLoaded;
    } else {
        info.cur_buffer = 0;
        info.stream_offset = info.second_offset = 0;
        info.stream_bytes = first;
        const int64_t limit = info.state == atrac::kStreamedLoopWithTail ? track->loop_limit() : INT64_MAX;
        if (start.file_offset >= limit) {
            const int64_t second_end = limit + track->second_whole();
            info.cur_buffer = 2;
            if (start.file_offset < second_end) {
                info.cur_buffer = 1;
                info.second_offset = static_cast<uint32_t>(start.file_offset - limit);
                info.stream_bytes += static_cast<uint32_t>(second_end - start.file_offset);
            }
        }
    }
    if (track->slot->codec) track->slot->codec->flush();
    track->set_codec_error(0u);
    ctx->r[2] = skip_frames(*track);
    track->store();
    wait_for_decoder(ctx);
}

// The second buffer

void sceAtracIsSecondBufferNeeded(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (track) ctx->r[2] = track->info.state == atrac::kStreamedLoopWithTail ? 1u : 0u;
}

void sceAtracGetSecondBufferInfo(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const bool needed = track->info.state == atrac::kStreamedLoopWithTail;
    put(ctx, ctx->r[5], needed ? track->loop_limit() : 0u);
    put(ctx, ctx->r[6], needed ? track->tail_bytes() : 0u);
    ctx->r[2] = needed ? 0u : kErrNoSecondBuffer;
}

void sceAtracSetSecondBuffer(CpuContext* ctx) {
    auto track = playable(ctx);
    if (!track) return;
    AtracInfo& info = track->info;
    if (ctx->r[6] < std::min<uint32_t>(track->tail_bytes(), info.frame_bytes * 3u)) {
        ctx->r[2] = kErrSizeTooSmall;
    } else if (info.state != atrac::kStreamedLoopWithTail) {
        ctx->r[2] = kErrNoSecondBuffer;
    } else {
        info.second_buffer = ctx->r[5];
        info.second_buffer_bytes = std::min(ctx->r[6], track->tail_bytes());
        track->store();
    }
}

// Questions

void sceAtracGetSoundSample(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const AtracInfo& info = track->info;
    const uint32_t first = static_cast<uint32_t>(info.first_sample);
    put(ctx, ctx->r[5], info.end_sample - first);
    put(ctx, ctx->r[6], info.loop_end != 0u ? info.loop_start - first : UINT32_MAX);
    put(ctx, ctx->r[7], info.loop_end != 0u ? info.loop_end - first : UINT32_MAX);
}

void sceAtracGetNextDecodePosition(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const AtracInfo& info = track->info;
    const bool done = info.decode_pos > info.end_sample;
    put(ctx, ctx->r[5], done ? 0u : info.decode_pos - static_cast<uint32_t>(info.first_sample));
    if (done) ctx->r[2] = kErrAllDecoded;
}

void sceAtracGetNextSample(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const AtracInfo& info = track->info;
    const uint32_t samples = track->samples_per_frame();
    const uint32_t left = info.decode_pos > info.end_sample ? 0u : info.end_sample + 1u - info.decode_pos;
    put(ctx, ctx->r[5], std::min(samples - info.decode_pos % samples, left));
}

void sceAtracGetMaxSample(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (track) put(ctx, ctx->r[5], track->samples_per_frame());
}

void sceAtracGetChannel(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (track) put(ctx, ctx->r[5], track->info.channels);
}

void sceAtracGetOutputChannel(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (track) put(ctx, ctx->r[5], static_cast<uint32_t>(track->slot->output_channels));
}

void sceAtracGetBitrate(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const uint32_t bits = track->info.frame_bytes * 352800u / 1000u;
    const bool plus = track->info.codec == atrac::kCodecAt3Plus;
    put(ctx, ctx->r[5], plus ? ((bits >> 11) + 8u) & ~15u : (bits + 511u) >> 10);
}

void sceAtracGetLoopStatus(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (!track) return;
    const AtracInfo& info = track->info;
    put(ctx, ctx->r[5], static_cast<uint32_t>(info.loop_num));
    put(ctx, ctx->r[6], info.loop_end != 0u && info.decode_pos <= info.loop_end ? 1u : 0u);
}

void sceAtracSetLoopNum(CpuContext* ctx) {
    auto track = playable(ctx);
    if (!track) return;
    if (track->info.loop_end == 0u) {
        ctx->r[2] = kErrNoLoop;
        return;
    }
    track->info.loop_num = static_cast<int32_t>(ctx->r[5]);
    track->store();
}

void sceAtracGetInternalErrorInfo(CpuContext* ctx) {
    const auto track = playable(ctx);
    if (track) put(ctx, ctx->r[5], track->codec_error());
}

// Decoding without a file: the program hands over single frames.

void sceAtracLowLevelInitDecoder(CpuContext* ctx) {
    auto track = find(ctx, ctx->r[4]);
    if (!track || !readable(ctx->mem, ctx->r[5], 12u)) {
        ctx->r[2] = kErrBadId;
        return;
    }
    const uint32_t channels = ctx->mem->read_u32(ctx->r[5]);
    const uint32_t output_channels = ctx->mem->read_u32(ctx->r[5] + 4u);
    const uint32_t frame_bytes = ctx->mem->read_u32(ctx->r[5] + 8u);
    const bool plus = track->slot->plus;
    const bool joint = !plus && channels == 2u && frame_bytes == 0xC0u;
    auto codec = channels <= 2u ? AtracCodec::create(plus, static_cast<int>(channels), frame_bytes, joint) : nullptr;
    if (!codec || output_channels < 1u || output_channels > 2u) {
        ctx->r[2] = kErrUnknownFormat;
        return;
    }
    track->slot->codec = std::move(codec);
    track->slot->output_channels = static_cast<int>(output_channels);
    track->info = {};
    track->info.atrac_id = ctx->r[4];
    track->info.state = atrac::kLowLevel;
    track->info.channels = static_cast<uint8_t>(channels);
    track->info.frame_bytes = static_cast<uint16_t>(frame_bytes);
    track->info.codec = static_cast<uint16_t>(plus ? atrac::kCodecAt3Plus : atrac::kCodecAt3);
    track->store();
    ctx->r[2] = 0u;
}

void sceAtracLowLevelDecode(CpuContext* ctx) {
    auto track = find(ctx, ctx->r[4]);
    if (!track || track->info.state != atrac::kLowLevel || !track->slot->codec) {
        ctx->r[2] = kErrBadId;
        return;
    }
    const uint32_t bytes = track->slot->codec->frame_bytes();
    std::vector<int16_t> pcm;
    const bool good = readable(ctx->mem, ctx->r[5], bytes) &&
                      track->slot->codec->decode(ctx->mem->host_ptr(ctx->r[5], bytes), track->slot->output_channels,
                                                 pcm) == AtracCodec::Status::Ok;
    const uint32_t written = good ? static_cast<uint32_t>(pcm.size() * sizeof(int16_t)) : 0u;
    track->set_codec_error(good ? 0u : kCodecErrBadFrame);
    if (good && ctx->r[7] != 0u && readable(ctx->mem, ctx->r[7], written))
        ctx->mem->write_block(ctx->r[7], pcm.data(), written);
    put(ctx, ctx->r[6], good ? bytes : 0u);
    put(ctx, ctx->r[8], written);
    ctx->r[2] = good ? 0u : kErrBadData;
    wait_for_decoder(ctx);
}

void sceAtracStartEntry(CpuContext* ctx) { ctx->r[2] = 0u; }

} // namespace

void reset_atrac() { g_library = {}; }

void register_sce_atrac(nid::NidRegistry& reg) {
    reg.register_by_name("sceAtrac3plus", "_sceAtracGetContextAddress", &get_context_address, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracAddStreamData", &sceAtracAddStreamData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracDecodeData", &sceAtracDecodeData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetAtracID", &sceAtracGetAtracID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBitrate", &sceAtracGetBitrate, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBufferInfoForReseting", &sceAtracGetBufferInfoForResetting, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBufferInfoForResetting", &sceAtracGetBufferInfoForResetting, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetChannel", &sceAtracGetChannel, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetInternalErrorInfo", &sceAtracGetInternalErrorInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetLoopStatus", &sceAtracGetLoopStatus, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetMaxSample", &sceAtracGetMaxSample, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetNextDecodePosition", &sceAtracGetNextDecodePosition, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetNextSample", &sceAtracGetNextSample, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetOutputChannel", &sceAtracGetOutputChannel, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetRemainFrame", &sceAtracGetRemainFrame, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSecondBufferInfo", &sceAtracGetSecondBufferInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundSample", &sceAtracGetSoundSample, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetStreamDataInfo", &sceAtracGetStreamDataInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracIsSecondBufferNeeded", &sceAtracIsSecondBufferNeeded, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracLowLevelDecode", &sceAtracLowLevelDecode, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracLowLevelInitDecoder", &sceAtracLowLevelInitDecoder, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracReinit", &sceAtracReinit, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracReleaseAtracID", &sceAtracReleaseAtracID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracResetPlayPosition", &sceAtracResetPlayPosition, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetAA3DataAndGetID", &sceAtracSetAA3DataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetAA3HalfwayBufferAndGetID", &sceAtracSetAA3HalfwayBufferAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetData", &sceAtracSetData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetHalfwayBuffer", &sceAtracSetHalfwayBuffer, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetHalfwayBufferAndGetID", &sceAtracSetHalfwayBufferAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetLoopNum", &sceAtracSetLoopNum, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetMOutData", &sceAtracSetMOutData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetMOutDataAndGetID", &sceAtracSetMOutDataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetMOutHalfwayBuffer", &sceAtracSetMOutHalfwayBuffer, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetMOutHalfwayBufferAndGetID", &sceAtracSetMOutHalfwayBufferAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetSecondBuffer", &sceAtracSetSecondBuffer, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracStartEntry", &sceAtracStartEntry, true);
    reg.register_by_name("sceATRAC3plus_Library", "_sceAtracGetContextAddress", &get_context_address, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracAddStreamData", &sceAtracAddStreamData, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracDecodeData", &sceAtracDecodeData, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetAtracID", &sceAtracGetAtracID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetBitrate", &sceAtracGetBitrate, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetBufferInfoForReseting", &sceAtracGetBufferInfoForResetting, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetBufferInfoForResetting", &sceAtracGetBufferInfoForResetting, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetChannel", &sceAtracGetChannel, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetInternalErrorInfo", &sceAtracGetInternalErrorInfo, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetLoopStatus", &sceAtracGetLoopStatus, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetMaxSample", &sceAtracGetMaxSample, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetNextDecodePosition", &sceAtracGetNextDecodePosition, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetNextSample", &sceAtracGetNextSample, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetOutputChannel", &sceAtracGetOutputChannel, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetRemainFrame", &sceAtracGetRemainFrame, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetSecondBufferInfo", &sceAtracGetSecondBufferInfo, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetSoundSample", &sceAtracGetSoundSample, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracGetStreamDataInfo", &sceAtracGetStreamDataInfo, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracIsSecondBufferNeeded", &sceAtracIsSecondBufferNeeded, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracLowLevelDecode", &sceAtracLowLevelDecode, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracLowLevelInitDecoder", &sceAtracLowLevelInitDecoder, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracReinit", &sceAtracReinit, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracReleaseAtracID", &sceAtracReleaseAtracID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracResetPlayPosition", &sceAtracResetPlayPosition, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetAA3DataAndGetID", &sceAtracSetAA3DataAndGetID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetAA3HalfwayBufferAndGetID", &sceAtracSetAA3HalfwayBufferAndGetID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetData", &sceAtracSetData, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetHalfwayBuffer", &sceAtracSetHalfwayBuffer, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetHalfwayBufferAndGetID", &sceAtracSetHalfwayBufferAndGetID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetLoopNum", &sceAtracSetLoopNum, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetMOutData", &sceAtracSetMOutData, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetMOutDataAndGetID", &sceAtracSetMOutDataAndGetID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetMOutHalfwayBuffer", &sceAtracSetMOutHalfwayBuffer, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetMOutHalfwayBufferAndGetID", &sceAtracSetMOutHalfwayBufferAndGetID, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracSetSecondBuffer", &sceAtracSetSecondBuffer, true);
    reg.register_by_name("sceATRAC3plus_Library", "sceAtracStartEntry", &sceAtracStartEntry, true);
}

} // namespace anypsp::prx
