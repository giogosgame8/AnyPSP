// Information about PSMF videos (psmf.prx).
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/mpeg_stream.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <optional>

namespace anypsp::prx {
namespace {

constexpr uint32_t kNotInitialized = 0x80615001u, kNotFound = 0x80615025u, kInvalidId = 0x80615100u;
constexpr uint32_t kInvalidValue = 0x806151FEu, kInvalidTime = 0x80615500u, kInvalidPsmf = 0x80615501u;
constexpr uint32_t kHeaderSize = 2048, kAnyAudio = 15;

// The program's object: a copy of some fields, where the header is, and which stream is chosen.
constexpr uint32_t kVersion = 0, kSize = 4, kHeader = 8, kStreamSize = 12, kStreamOffset = 16, kCurrent = 20,
                   kObjectSize = 24;

std::optional<media::PsmfInfo> read_header(const CpuContext* ctx, uint32_t address) {
    if (!guest_range_valid(ctx->mem, address, kHeaderSize)) return std::nullopt;
    return media::read_psmf_header({ctx->mem->host_ptr(address, kHeaderSize), kHeaderSize});
}

/// The header that the object in $a0 stands for. Sets the result when there is none.
std::optional<media::PsmfInfo> find_info(CpuContext* ctx) {
    std::optional<media::PsmfInfo> info;
    if (guest_range_valid(ctx->mem, ctx->r[4], kObjectSize)) info = read_header(ctx, ctx->mem->read_u32(ctx->r[4] + kHeader));
    if (!info) ctx->r[2] = kNotInitialized;
    return info;
}
const media::PsmfInfo::Stream* current_stream(CpuContext* ctx, const media::PsmfInfo& info) {
    const uint32_t index = ctx->mem->read_u32(ctx->r[4] + kCurrent);
    if (index < info.streams.size()) return &info.streams[index];
    ctx->r[2] = kInvalidId;
    return nullptr;
}
/// Stores `value` where an argument points to.
bool store(CpuContext* ctx, uint32_t address, uint32_t value) {
    if (!guest_range_valid(ctx->mem, address, 4)) {
        ctx->r[2] = kInvalidValue;
        return false;
    }
    ctx->mem->write_u32(address, value);
    ctx->r[2] = 0;
    return true;
}

void scePsmfSetPsmf(CpuContext* ctx) {
    const uint32_t object = ctx->r[4], header = ctx->r[5];
    const auto info = read_header(ctx, header);
    if (!info || !guest_range_valid(ctx->mem, object, kObjectSize)) {
        ctx->r[2] = info ? kInvalidValue : kInvalidPsmf;
        return;
    }
    GuestMemory& memory = *ctx->mem;
    memory.write_u32(object + kVersion, info->version);
    memory.write_u32(object + kSize, info->stream_offset);
    memory.write_u32(object + kHeader, header);
    memory.write_u32(object + kStreamSize, info->stream_size);
    memory.write_u32(object + kStreamOffset, info->stream_offset);
    memory.write_u32(object + kCurrent, 0);
    ctx->r[2] = 0;
}
void scePsmfVerifyPsmf(CpuContext* ctx) { ctx->r[2] = read_header(ctx, ctx->r[4]) ? 0 : kInvalidPsmf; }

/// These two take the header itself.
void scePsmfQueryStreamOffset(CpuContext* ctx) {
    const auto info = read_header(ctx, ctx->r[4]);
    if (store(ctx, ctx->r[5], info ? info->stream_offset : 0) && !info) ctx->r[2] = kInvalidPsmf;
}
void scePsmfQueryStreamSize(CpuContext* ctx) {
    const auto info = read_header(ctx, ctx->r[4]);
    if (store(ctx, ctx->r[5], info ? info->stream_size : 0) && !info) ctx->r[2] = kInvalidPsmf;
}

void scePsmfGetPsmfVersion(CpuContext* ctx) {
    if (const auto info = find_info(ctx)) ctx->r[2] = info->version;
}
void scePsmfGetHeaderSize(CpuContext* ctx) {
    if (const auto info = find_info(ctx)) store(ctx, ctx->r[5], info->stream_offset);
}
void scePsmfGetStreamSize(CpuContext* ctx) {
    if (const auto info = find_info(ctx)) store(ctx, ctx->r[5], info->stream_size);
}
void scePsmfGetPresentationStartTime(CpuContext* ctx) {
    if (const auto info = find_info(ctx)) store(ctx, ctx->r[5], info->start_time);
}
void scePsmfGetPresentationEndTime(CpuContext* ctx) {
    if (const auto info = find_info(ctx)) store(ctx, ctx->r[5], info->end_time);
}

// ---- Streams

bool has_type(const media::PsmfInfo::Stream& stream, uint32_t type) {
    return stream.type == type || (type == kAnyAudio && (stream.type == 1 || stream.type == 2));
}

void scePsmfGetNumberOfStreams(CpuContext* ctx) {
    if (const auto info = find_info(ctx)) ctx->r[2] = static_cast<uint32_t>(info->streams.size());
}
void scePsmfGetNumberOfSpecificStreams(CpuContext* ctx) {
    const uint32_t type = ctx->r[5];
    if (const auto info = find_info(ctx)) {
        ctx->r[2] = static_cast<uint32_t>(std::count_if(info->streams.begin(), info->streams.end(),
                                                        [&](const auto& stream) { return has_type(stream, type); }));
    }
}
void scePsmfSpecifyStream(CpuContext* ctx) {
    const auto info = find_info(ctx);
    if (!info) return;
    ctx->r[2] = kInvalidId;
    if (ctx->r[5] >= info->streams.size()) return;
    ctx->mem->write_u32(ctx->r[4] + kCurrent, ctx->r[5]);
    ctx->r[2] = 0;
}
template <typename Match>
void specify_stream(CpuContext* ctx, Match match) {
    const auto info = find_info(ctx);
    if (!info) return;
    ctx->r[2] = kInvalidId;
    for (uint32_t i = 0; i < info->streams.size(); ++i) {
        if (!match(info->streams[i])) continue;
        ctx->mem->write_u32(ctx->r[4] + kCurrent, i);
        ctx->r[2] = 0;
        return;
    }
}
void scePsmfSpecifyStreamWithStreamType(CpuContext* ctx) {
    specify_stream(ctx, [type = ctx->r[5], channel = ctx->r[6]](const auto& stream) {
        return has_type(stream, type) && stream.channel == channel;
    });
}
void scePsmfSpecifyStreamWithStreamTypeNumber(CpuContext* ctx) {
    specify_stream(ctx, [type = ctx->r[5], left = ctx->r[6]](const auto& stream) mutable {
        return has_type(stream, type) && left-- == 0;
    });
}
void scePsmfGetCurrentStreamType(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (stream && store(ctx, ctx->r[5], stream->type)) store(ctx, ctx->r[6], stream->channel);
}
void scePsmfGetCurrentStreamNumber(CpuContext* ctx) {
    if (find_info(ctx)) ctx->r[2] = ctx->mem->read_u32(ctx->r[4] + kCurrent);
}
void scePsmfGetVideoInfo(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (!stream) return;
    if (stream->type != 0) ctx->r[2] = kInvalidId;
    else if (store(ctx, ctx->r[5], stream->width)) store(ctx, ctx->r[5] + 4, stream->height);
}
void scePsmfGetAudioInfo(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (!stream) return;
    if (!has_type(*stream, kAnyAudio)) ctx->r[2] = kInvalidId;
    else if (store(ctx, ctx->r[5], stream->channels)) store(ctx, ctx->r[5] + 4, stream->frequency);
}

// ---- Entry points

void store_entry(CpuContext* ctx, uint32_t address, const media::EntryPoint& entry) {
    const bool good = store(ctx, address, entry.time) && store(ctx, address + 4, entry.packet) &&
                      store(ctx, address + 8, entry.index) && store(ctx, address + 12, entry.picture_offset);
    if (good) ctx->r[2] = 0;
}
/// The last entry point that is not after `time`. Sets the result when there is none.
std::optional<uint32_t> find_entry(CpuContext* ctx, const media::PsmfInfo& info,
                                   const media::PsmfInfo::Stream& stream, uint32_t time) {
    ctx->r[2] = kInvalidTime;
    if (time < info.start_time || time > info.end_time) return std::nullopt;
    ctx->r[2] = kNotFound;
    std::optional<uint32_t> found;
    for (uint32_t i = 0; i < stream.entry_points.size() && stream.entry_points[i].time <= time; ++i) found = i;
    return found;
}

void scePsmfGetNumberOfEPentries(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (stream) ctx->r[2] = static_cast<uint32_t>(stream->entry_points.size());
}
void scePsmfCheckEPmap(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (stream) ctx->r[2] = stream->entry_points.empty() ? kNotFound : 0;
}
void scePsmfGetEPWithId(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (!stream) return;
    if (ctx->r[5] >= stream->entry_points.size()) ctx->r[2] = kNotFound;
    else store_entry(ctx, ctx->r[6], stream->entry_points[ctx->r[5]]);
}
void scePsmfGetEPWithTimestamp(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (!stream) return;
    if (const auto index = find_entry(ctx, *info, *stream, ctx->r[5])) {
        store_entry(ctx, ctx->r[6], stream->entry_points[*index]);
    }
}
void scePsmfGetEPidWithTimestamp(CpuContext* ctx) {
    const auto info = find_info(ctx);
    const auto* const stream = info ? current_stream(ctx, *info) : nullptr;
    if (!stream) return;
    if (const auto index = find_entry(ctx, *info, *stream, ctx->r[5])) ctx->r[2] = *index;
}

/// Marks are not read yet. None of the known videos has any.
void no_marks(CpuContext* ctx) { ctx->r[2] = 0; }
void no_operation(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_psmf(nid::NidRegistry& reg) {
    reg.register_by_name("scePsmf", "scePsmfInit", &no_operation, true);
    reg.register_by_name("scePsmf", "scePsmfTerm", &no_operation, true);
    reg.register_by_name("scePsmf", "scePsmfSetPsmf", &scePsmfSetPsmf, true);
    reg.register_by_name("scePsmf", "scePsmfVerifyPsmf", &scePsmfVerifyPsmf, true);
    reg.register_by_name("scePsmf", "scePsmfQueryStreamOffset", &scePsmfQueryStreamOffset, true);
    reg.register_by_name("scePsmf", "scePsmfQueryStreamSize", &scePsmfQueryStreamSize, true);
    reg.register_by_name("scePsmf", "scePsmfGetPsmfVersion", &scePsmfGetPsmfVersion, true);
    reg.register_by_name("scePsmf", "scePsmfGetHeaderSize", &scePsmfGetHeaderSize, true);
    reg.register_by_name("scePsmf", "scePsmfGetStreamSize", &scePsmfGetStreamSize, true);
    reg.register_by_name("scePsmf", "scePsmfGetPresentationStartTime", &scePsmfGetPresentationStartTime, true);
    reg.register_by_name("scePsmf", "scePsmfGetPresentationEndTime", &scePsmfGetPresentationEndTime, true);
    reg.register_by_name("scePsmf", "scePsmfGetNumberOfStreams", &scePsmfGetNumberOfStreams, true);
    reg.register_by_name("scePsmf", "scePsmfGetNumberOfSpecificStreams", &scePsmfGetNumberOfSpecificStreams, true);
    reg.register_by_name("scePsmf", "scePsmfSpecifyStream", &scePsmfSpecifyStream, true);
    reg.register_by_name("scePsmf", "scePsmfSpecifyStreamWithStreamType", &scePsmfSpecifyStreamWithStreamType, true);
    reg.register_by_name("scePsmf", "scePsmfSpecifyStreamWithStreamTypeNumber", &scePsmfSpecifyStreamWithStreamTypeNumber, true);
    reg.register_by_name("scePsmf", "scePsmfGetCurrentStreamType", &scePsmfGetCurrentStreamType, true);
    reg.register_by_name("scePsmf", "scePsmfGetCurrentStreamNumber", &scePsmfGetCurrentStreamNumber, true);
    reg.register_by_name("scePsmf", "scePsmfGetVideoInfo", &scePsmfGetVideoInfo, true);
    reg.register_by_name("scePsmf", "scePsmfGetAudioInfo", &scePsmfGetAudioInfo, true);
    reg.register_by_name("scePsmf", "scePsmfGetNumberOfEPentries", &scePsmfGetNumberOfEPentries, true);
    reg.register_by_name("scePsmf", "scePsmfCheckEPmap", &scePsmfCheckEPmap, true);
    reg.register_by_name("scePsmf", "scePsmfGetEPWithId", &scePsmfGetEPWithId, true);
    reg.register_by_name("scePsmf", "scePsmfGetEPWithTimestamp", &scePsmfGetEPWithTimestamp, true);
    reg.register_by_name("scePsmf", "scePsmfGetEPidWithTimestamp", &scePsmfGetEPidWithTimestamp, true);
    reg.register_by_name("scePsmf", "scePsmfGetNumberOfPsmfMarks", &no_marks, false);
    reg.register_by_name("scePsmf", "scePsmfGetPsmfMark", &no_marks, false);
}

} // namespace anypsp::prx
