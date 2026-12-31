// sceMp4 (libmp4.prx): takes MP4 files apart that the program reads itself, and decodes their AAC sound.
// sceMpegAvcDecode decodes the pictures. How the calls work and what is where in a track's memory follows the
// description in JPCSP; the two programs in video/mp4 of pspautotests show how they are used.
// Different from JPCSP: times are counted from the file's start, so they stay right after a jump.
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "media/mp4_file.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

using media::Mp4File;

constexpr uint32_t kInvalidValue = 0x80617003u, kInvalidSample = 0x80617006u;
constexpr uint32_t kNoRoom = 0x80617009u, kNoMoreData = 0x8061700Au, kAacFailed = 0x80617141u;

constexpr uint32_t kVideo = 0x10, kSound = 0x20; // in the type of a track
constexpr uint32_t kCurrentSample = 0xFFFFFFFFu;
constexpr uint32_t kFrameSamples = 1024, kAuBytes = 24;
constexpr uint64_t kGetMicroseconds = 100, kAacMicroseconds = 1500;

/// The program's functions for its file: (argument, ...).
struct FileCalls {
    uint32_t argument = 0, tell = 0, seek = 0, read = 0;
};

/// The memory of a track. Its state is there, as on the PSP.
struct Track {
    enum Field : uint32_t {
        NextSample = 36, TimeScale = 40, Duration = 44, SampleCount = 48, Type = 60,
        Memory = 68, Slots = 72, SampleBytes = 76, Extra = 80, Data = 84, DataBytes = 88, SlotMemory = 92, SlotBytes = 96,
        ByteRing = 100, SampleRing = 140, FilePosition = 184, Movie = 208, ReadBuffer = 224, ReadBytes = 228,
        ReadAvailable = 232, Size = 240
    };
    GuestMemory& memory;
    uint32_t address;
    uint32_t get(uint32_t field) const { return memory.read_u32(address + field); }
    void set(uint32_t field, uint32_t value) const { memory.write_u32(address + field, value); }
};

/// One of the two ring buffers in a track's memory: the data, and one entry for each sample in it.
struct Ring {
    enum Field : uint32_t { Total = 0, Read = 4, Written = 8, Used = 12, Unit = 16, Buffer = 20, Owner = 36, Size = 40 };
    Track track;
    uint32_t offset;
    uint32_t get(Field field) const { return track.get(offset + field); }
    void set(Field field, uint32_t value) const { track.set(offset + field, value); }
    uint32_t free() const { return get(Total) - get(Used); }
    void add(uint32_t count) const {
        set(Written, (get(Written) + count) % std::max(get(Total), 1u));
        set(Used, get(Used) + count);
    }
    void take(uint32_t count) const {
        set(Read, (get(Read) + count) % std::max(get(Total), 1u));
        set(Used, get(Used) - count);
    }
    void clear() const {
        set(Read, 0);
        set(Written, 0);
        set(Used, 0);
    }
};

struct Movie {
    FileCalls calls;
    Mp4File file;
    std::map<uint32_t, FileCalls> tracks; // by address
    std::map<uint32_t, bool> jumped;      // by address: the next picture does not follow the last one
    bool reading = false;                 // a thread uses the program's functions
};

std::map<uint32_t, std::shared_ptr<Movie>> g_movies; // by address
std::map<uint32_t, std::unique_ptr<media::AacDecoder>> g_sound; // by address
uint32_t g_channels = 2; // of the sound that was taken last
uint32_t g_program = 0;

bool valid(const CpuContext* ctx, uint32_t address, uint32_t size) { return guest_range_valid(ctx->mem, address, size); }

void finish(CpuContext* ctx, uint32_t result, uint64_t microseconds) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
    ctx->r[2] = result;
}

void forget_everything() {
    g_movies.clear();
    g_sound.clear();
    g_channels = 2;
}

void sceMp4Init(CpuContext* ctx) {
    forget_everything();
    ctx->r[2] = 0;
}

/// The movie in $a0. Sets the result when there is none.
std::shared_ptr<Movie> find_movie(CpuContext* ctx) {
    if (g_program != program_number()) {
        g_program = program_number();
        forget_everything();
    }
    const auto it = g_movies.find(ctx->r[4]);
    ctx->r[2] = it != g_movies.end() ? 0 : kInvalidValue;
    return it != g_movies.end() ? it->second : nullptr;
}

const Mp4File::Track* find_kind(const Movie& movie, uint32_t type) {
    if (type & kVideo) return movie.file.find(Mp4File::Track::Kind::Avc);
    if (type & kSound) return movie.file.find(Mp4File::Track::Kind::Aac);
    return nullptr;
}

/// The movie in $a0 with the track in $a1. Sets the result when one is missing.
struct Place {
    std::shared_ptr<Movie> movie;
    Track track;
    const Mp4File::Track* content;
    uint32_t type;
};
std::optional<Place> find_track(CpuContext* ctx) {
    const auto movie = find_movie(ctx);
    if (!movie) return std::nullopt;
    ctx->r[2] = kInvalidValue;
    if (!movie->tracks.contains(ctx->r[5]) || !valid(ctx, ctx->r[5], Track::Size)) return std::nullopt;
    const Track track{*ctx->mem, ctx->r[5]};
    const uint32_t type = track.get(Track::Type);
    const auto* const content = find_kind(*movie, type);
    if (!content) return std::nullopt;
    ctx->r[2] = 0;
    return Place{movie, track, content, type};
}

// ---- The program's file

bool read_file(CpuContext* ctx, const FileCalls& calls, uint64_t position, uint32_t buffer, uint32_t bytes, uint32_t& got) {
    constexpr uint32_t kFromStart = 0;
    const auto [low, high] = call_guest_function(
        ctx, calls.seek,
        {calls.argument, 0, static_cast<uint32_t>(position), static_cast<uint32_t>(position >> 32), kFromStart});
    if (static_cast<int32_t>(high) < 0) return false;
    if ((uint64_t{high} << 32 | low) != position) return false;
    const auto count = static_cast<int32_t>(call_guest_function(ctx, calls.read, {calls.argument, buffer, bytes}).first);
    got = std::min(static_cast<uint32_t>(std::max(count, 0)), bytes);
    return count > 0;
}

/// Finds the file's `moov` box and returns what is in it.
std::vector<uint8_t> read_header(CpuContext* ctx, const FileCalls& calls, uint32_t buffer, uint32_t buffer_bytes) {
    constexpr uint32_t kMovieBox = 0x6D6F6F76; // moov
    constexpr uint64_t kMostBytes = 32u << 20; // more than the PSP has memory for
    std::vector<uint8_t> content;
    for (uint64_t at = 0;;) {
        uint32_t got = 0;
        if (!read_file(ctx, calls, at, buffer, buffer_bytes, got) || got < 16) return {};
        const auto be32 = [&](uint32_t offset) {
            uint32_t value = 0;
            for (uint32_t i = 0; i < 4; ++i) value = value << 8 | ctx->mem->read_u8(buffer + offset + i);
            return value;
        };
        uint64_t size = be32(0), header = 8;
        const uint32_t type = be32(4);
        if (size == 1) {
            size = uint64_t{be32(8)} << 32 | be32(12);
            header = 16;
        }
        if (size < header) return {}; // damaged, or the last box
        if (type != kMovieBox) {
            if (size > uint64_t{INT64_MAX} - at) return {};
            at += size;
            continue;
        }
        if (size > kMostBytes) return {};
        uint32_t skip = static_cast<uint32_t>(header);
        for (uint64_t done = 0; done < size;) {
            const auto part = static_cast<uint32_t>(std::min<uint64_t>(got, size - done));
            if (part > skip) {
                const uint8_t* const bytes = ctx->mem->host_ptr(buffer + skip, part - skip);
                content.insert(content.end(), bytes, bytes + (part - skip));
            }
            skip = 0;
            done += part;
            if (done < size && !read_file(ctx, calls, at + done, buffer, buffer_bytes, got)) return {};
        }
        return content;
    }
}

FileCalls read_calls(const CpuContext* ctx, uint32_t address) {
    const auto word = [&](uint32_t i) { return ctx->mem->read_u32(address + i * 4); };
    return {word(0), word(1), word(2), word(3)};
}

/// (movie, functions, buffer, its size)
void sceMp4Create(CpuContext* ctx) {
    (void)find_movie(ctx); // forgets those of an earlier program
    const uint32_t address = ctx->r[4], buffer = ctx->r[6], bytes = ctx->r[7];
    ctx->r[2] = kInvalidValue;
    if (!valid(ctx, address, 4) || !valid(ctx, ctx->r[5], 16) || bytes < 16 || !valid(ctx, buffer, bytes)) return;
    auto movie = std::make_shared<Movie>();
    movie->calls = read_calls(ctx, ctx->r[5]);
    if (!movie->calls.seek || !movie->calls.read) return;
    const auto header = read_header(ctx, movie->calls, buffer, bytes);
    auto file = media::read_mp4_header(header);
    ctx->r[2] = kInvalidValue;
    if (!file) return;
    movie->file = std::move(*file);
    g_movies[address] = std::move(movie);
    ctx->r[2] = 0;
}
void sceMp4Delete(CpuContext* ctx) {
    if (find_movie(ctx)) g_movies.erase(ctx->r[4]);
}

/// (movie, {number of tracks, 0, duration})
void sceMp4GetMovieInfo(CpuContext* ctx) {
    const auto movie = find_movie(ctx);
    if (!movie || !valid(ctx, ctx->r[5], 12)) return;
    const auto& file = movie->file;
    ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(file.tracks.size()));
    ctx->mem->write_u32(ctx->r[5] + 4, 0);
    ctx->mem->write_u32(ctx->r[5] + 8, static_cast<uint32_t>(file.time_scale ? file.duration * 90000 / file.time_scale : file.duration));
}
void sceMp4GetNumberOfSpecificTrack(CpuContext* ctx) {
    if (const auto movie = find_movie(ctx)) ctx->r[2] = find_kind(*movie, ctx->r[5]) ? 1 : 0;
}

/// (movie, type, 0, functions, track)
void sceMp4RegistTrack(CpuContext* ctx) {
    const auto movie = find_movie(ctx);
    if (!movie) return;
    const uint32_t type = ctx->r[5], address = ctx->r[8];
    const auto* const content = find_kind(*movie, type);
    ctx->r[2] = kInvalidValue;
    if (!content || !valid(ctx, address, Track::Size)) return;
    const Track track{*ctx->mem, address};
    track.set(Track::NextSample, 0);
    track.set(Track::TimeScale, content->time_scale);
    track.set(Track::Duration, static_cast<uint32_t>(content->duration));
    track.set(Track::SampleCount, static_cast<uint32_t>(content->samples.size()));
    track.set(52, address + 240);
    track.set(56, address + Track::Slots);
    track.set(Track::Type, type);
    movie->tracks[address] = valid(ctx, ctx->r[7], 16) ? read_calls(ctx, ctx->r[7]) : movie->calls;
    movie->jumped[address] = true;
    ctx->r[2] = 0;
}
void sceMp4UnregistTrack(CpuContext* ctx) {
    const auto movie = find_movie(ctx);
    if (!movie) return;
    movie->tracks.erase(ctx->r[5]);
    movie->jumped.erase(ctx->r[5]);
}

// ---- The buffer of a track

uint32_t data_bytes(uint32_t slots, uint32_t sample_bytes, uint32_t extra) { return std::max(slots * sample_bytes, extra * 2); }

/// (type, samples, bytes of the largest sample, ?, bytes to read at once)
void sceMp4TrackSampleBufQueryMemSize(CpuContext* ctx) {
    ctx->r[2] = data_bytes(ctx->r[5], ctx->r[6], ctx->r[7]) + ctx->r[5] * 64 + ctx->r[8] + 256;
}

/// (movie, track, memory, its size, then as for sceMp4TrackSampleBufQueryMemSize)
void sceMp4TrackSampleBufConstruct(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    const Track& track = place->track;
    const uint32_t memory = ctx->r[6], size = ctx->r[7];
    const uint32_t slots = guest_arg(ctx, 4), sample_bytes = guest_arg(ctx, 5), extra = guest_arg(ctx, 6);
    const uint32_t read_bytes = guest_arg(ctx, 7);
    ctx->r[2] = kInvalidValue;
    if (slots == 0 || read_bytes == 0 || !valid(ctx, memory, size)) return;
    const uint32_t slot_memory = (memory + 63) & ~63u, data = slot_memory + slots * 64;
    const uint32_t bytes = data_bytes(slots, sample_bytes, extra);
    // The product may overflow; nothing is written outside of the program's memory then.
    if (uint64_t{slots} * 64 + bytes + 48 + read_bytes > size || !valid(ctx, data, bytes)) return;
    track.set(Track::Memory, memory);
    track.set(Track::Slots, slots);
    track.set(Track::SampleBytes, sample_bytes);
    track.set(Track::Extra, extra);
    track.set(Track::Data, data);
    track.set(Track::DataBytes, bytes);
    track.set(Track::SlotMemory, slot_memory);
    track.set(Track::SlotBytes, slots * 64);
    const auto set_ring = [&](uint32_t offset, uint32_t total, uint32_t unit, uint32_t buffer) {
        for (uint32_t i = 0; i < Ring::Size; i += 4) track.set(offset + i, 0);
        const Ring ring{track, offset};
        ring.set(Ring::Total, total);
        ring.set(Ring::Unit, unit);
        ring.set(Ring::Buffer, buffer);
        ring.set(Ring::Owner, ctx->r[4]);
    };
    set_ring(Track::ByteRing, bytes, 1, data);
    set_ring(Track::SampleRing, slots, 64, slot_memory);
    track.set(Track::ByteRing + 28, track.address + Track::FilePosition);
    track.set(180, track.address + Track::FilePosition);
    for (uint32_t i = Track::FilePosition; i < Track::Size; i += 4) track.set(i, 0);
    track.set(Track::FilePosition, 0xFFFFFFFFu); // nothing read yet
    track.set(Track::FilePosition + 4, 0xFFFFFFFFu);
    track.set(Track::Movie, ctx->r[4]);
    track.set(Track::ReadBuffer, data + bytes + 48);
    track.set(Track::ReadBytes, read_bytes);
    track.set(Track::Size - 4, 1);
    ctx->r[2] = 0;
}
void sceMp4TrackSampleBufDestruct(CpuContext* ctx) { ctx->r[2] = 0; }

void sceMp4TrackSampleBufFlush(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    Ring{place->track, Track::ByteRing}.clear();
    Ring{place->track, Track::SampleRing}.clear();
    place->movie->jumped[place->track.address] = true;
}

/// (movie, track, sample): the next one to load.
void sceMp4PutSampleNum(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    if (ctx->r[6] >= place->content->samples.size()) {
        ctx->r[2] = kInvalidSample;
        return;
    }
    place->track.set(Track::NextSample, ctx->r[6]);
    place->movie->jumped[place->track.address] = true;
}

/// (movie, track, samples, bytes): how much more fits.
void sceMp4TrackSampleBufAvailableSize(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    const uint32_t samples = Ring{place->track, Track::SampleRing}.free(), bytes = Ring{place->track, Track::ByteRing}.free();
    if (valid(ctx, ctx->r[6], 4)) ctx->mem->write_u32(ctx->r[6], samples);
    if (valid(ctx, ctx->r[7], 4)) ctx->mem->write_u32(ctx->r[7], bytes);
    if (static_cast<int32_t>(samples) < 0 || static_cast<int32_t>(bytes) < 0) ctx->r[2] = kNoRoom;
}

/// Copies between the byte ring and `data`, from the ring's position `at` on.
template <typename Copy> void in_ring(const Ring& ring, uint32_t at, uint32_t bytes, Copy copy) {
    const uint32_t total = ring.get(Ring::Total), buffer = ring.get(Ring::Buffer);
    for (uint32_t done = 0; done < bytes;) {
        const uint32_t part = std::min(bytes - done, total - at);
        copy(buffer + at, done, part);
        done += part;
        at = 0;
    }
}

/// Loads one sample into the track's buffers. False at the end, when it does not fit, or when the file cannot be read.
bool load_sample(CpuContext* ctx, const Place& place, const FileCalls& calls) {
    const Track& track = place.track;
    const Ring bytes{track, Track::ByteRing}, slots{track, Track::SampleRing};
    const uint32_t number = track.get(Track::NextSample);
    if (number >= place.content->samples.size()) return false;
    const Mp4File::Sample& sample = place.content->samples[number];
    if (static_cast<int32_t>(slots.free()) <= 0 || sample.size > bytes.free()) return false;
    const uint32_t buffer = track.get(Track::ReadBuffer), read_bytes = track.get(Track::ReadBytes);
    if (read_bytes == 0 || !valid(ctx, buffer, read_bytes)) return false;

    std::vector<uint8_t> data(sample.size);
    for (uint32_t done = 0; done < sample.size;) {
        const uint64_t at = sample.offset + done;
        uint64_t position = uint64_t{track.get(Track::FilePosition + 4)} << 32 | track.get(Track::FilePosition);
        uint32_t available = track.get(Track::ReadAvailable);
        if (at < position || at - position >= available) {
            position = at - at % read_bytes; // the PSP always reads whole blocks
            track.set(Track::ReadAvailable, 0);
            if (!read_file(ctx, calls, position, buffer, read_bytes, available)) return false;
            track.set(Track::FilePosition, static_cast<uint32_t>(position));
            track.set(Track::FilePosition + 4, static_cast<uint32_t>(position >> 32));
            track.set(Track::ReadAvailable, available);
            if (at - position >= available) return false; // the file ends here
        }
        const auto inside = static_cast<uint32_t>(at - position);
        const uint32_t part = std::min(sample.size - done, available - inside);
        ctx->mem->read_block(buffer + inside, data.data() + done, part);
        done += part;
    }
    // Another thread may have moved the track while the file was read.
    if (track.get(Track::NextSample) != number || sample.size > bytes.free() ||
        !valid(ctx, bytes.get(Ring::Buffer), bytes.get(Ring::Total)) || bytes.get(Ring::Written) >= bytes.get(Ring::Total)) {
        return false;
    }
    in_ring(bytes, bytes.get(Ring::Written), sample.size, [&](uint32_t address, uint32_t from, uint32_t count) {
        ctx->mem->write_block(address, data.data() + from, count);
    });
    bytes.add(sample.size);
    slots.add(1);
    track.set(Track::NextSample, number + 1);
    return true;
}

/// (movie, track, samples): loads as many as fit. Returns how many.
void sceMp4TrackSampleBufPut(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    const auto wanted = static_cast<int32_t>(ctx->r[6]);
    // One thread after another: they share the file's position.
    while (place->movie->reading) {
        if (!guest_runtime_active() || guest_wait_error() != 0u) return;
        guest_delay_us(ctx, kGetMicroseconds);
    }
    place->movie->reading = true;
    const FileCalls calls = place->movie->tracks[place->track.address];
    int32_t loaded = 0;
    while (loaded < wanted && load_sample(ctx, *place, calls)) ++loaded;
    place->movie->reading = false;
    ctx->r[2] = static_cast<uint32_t>(loaded);
}

// ---- Samples

uint32_t clock_time(const Mp4File::Track& track, int64_t time) { return static_cast<uint32_t>(track.to_clock(time)); }

void write_sample_info(CpuContext* ctx, uint32_t out, const Mp4File::Track& track, uint32_t number) {
    constexpr uint32_t kWords = 10;
    if (!valid(ctx, out, kWords * 4)) return;
    const Mp4File::Sample& sample = track.samples[number];
    const uint32_t words[kWords] = {number, sample.size, static_cast<uint32_t>(sample.offset), 0, clock_time(track, sample.duration),
                                    0, 0, clock_time(track, sample.decoded_at), 0, clock_time(track, sample.shown_at)};
    for (uint32_t i = 0; i < kWords; ++i) ctx->mem->write_u32(out + i * 4, words[i]);
}

/// (movie, track, sample or -1 for the next one to load, info)
void sceMp4GetSampleInfo(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    const uint32_t number = ctx->r[6] == kCurrentSample ? place->track.get(Track::NextSample) : ctx->r[6];
    if (number >= place->content->samples.size()) {
        ctx->r[2] = kInvalidSample;
        return;
    }
    write_sample_info(ctx, ctx->r[7], *place->content, number);
}

/// (movie, track, 0 back or 1 forward, sample): the nearest other sample where decoding can start.
void sceMp4SearchSyncSampleNum(CpuContext* ctx) {
    const auto place = find_track(ctx);
    if (!place) return;
    if (ctx->r[6] > 1) {
        ctx->r[2] = kInvalidValue;
        return;
    }
    const auto& samples = place->content->samples;
    const auto count = static_cast<int64_t>(samples.size());
    const auto from = static_cast<int64_t>(static_cast<int32_t>(ctx->r[7]));
    int64_t before = 0, after = -1;
    for (int64_t i = 0; i < std::min(from, count); ++i) {
        if (samples[static_cast<size_t>(i)].sync) before = i;
    }
    for (int64_t i = std::max<int64_t>(from + 1, 0); i < count && after < 0; ++i) {
        if (samples[static_cast<size_t>(i)].sync) after = i;
    }
    if (ctx->r[6] == 0) {
        ctx->r[2] = static_cast<uint32_t>(before);
    } else if (after >= 0) {
        ctx->r[2] = static_cast<uint32_t>(after);
    } else { // none follows: the last one there is
        const bool here = from >= 0 && from < count && samples[static_cast<size_t>(from)].sync;
        ctx->r[2] = static_cast<uint32_t>(here ? from : before);
    }
}

/// (movie, track, {0, duration, samples}), for sound also {sample rate, channels}
void get_track_info(CpuContext* ctx, bool sound) {
    const auto place = find_track(ctx);
    if (!place || !valid(ctx, ctx->r[6], sound ? 20 : 12)) return;
    const auto& content = *place->content;
    int64_t duration = 0;
    for (const auto& sample : content.samples) duration += sample.duration;
    const auto put = [&](uint32_t i, uint32_t value) { ctx->mem->write_u32(ctx->r[6] + i * 4, value); };
    put(0, 0);
    put(1, clock_time(content, duration));
    put(2, static_cast<uint32_t>(content.samples.size()));
    if (!sound) return;
    put(3, content.time_scale);
    put(4, content.channels);
}
void sceMp4GetAvcTrackInfoData(CpuContext* ctx) { get_track_info(ctx, false); }
void sceMp4GetAacTrackInfoData(CpuContext* ctx) { get_track_info(ctx, true); }

/// An access unit as sceMpeg has it: when it is shown and decoded, 64 bits each with the high word first,
/// then a buffer and the size of what is in it.
void write_au(CpuContext* ctx, uint32_t au, int64_t shown, int64_t decoded, uint32_t bytes) {
    ctx->mem->write_u32(au, static_cast<uint32_t>(static_cast<uint64_t>(shown) >> 32));
    ctx->mem->write_u32(au + 4, static_cast<uint32_t>(shown));
    ctx->mem->write_u32(au + 8, static_cast<uint32_t>(static_cast<uint64_t>(decoded) >> 32));
    ctx->mem->write_u32(au + 12, static_cast<uint32_t>(decoded));
    ctx->mem->write_u32(au + 20, bytes);
}

/// (movie, buffer, au)
void sceMp4InitAu(CpuContext* ctx) {
    if (!valid(ctx, ctx->r[6], kAuBytes)) {
        ctx->r[2] = kInvalidValue;
        return;
    }
    write_au(ctx, ctx->r[6], 0, 0, 0);
    ctx->mem->write_u32(ctx->r[6] + 16, ctx->r[5]);
    ctx->r[2] = 0;
}

/// (movie, track, au, info or 0): takes the oldest sample out of the track's buffers.
void get_access_unit(CpuContext* ctx, uint32_t kind) {
    const auto place = find_track(ctx);
    if (!place) return;
    const uint32_t au = ctx->r[6], info = ctx->r[7];
    const Track& track = place->track;
    const Mp4File::Track& content = *place->content;
    const Ring bytes{track, Track::ByteRing}, slots{track, Track::SampleRing};
    ctx->r[2] = kInvalidValue;
    if (!(place->type & kind) || !valid(ctx, au, kAuBytes)) return;
    const uint32_t waiting = slots.get(Ring::Used), next = track.get(Track::NextSample);
    if (static_cast<int32_t>(waiting) <= 0) {
        ctx->r[2] = kNoMoreData;
        return;
    }
    if (next < waiting || next > content.samples.size()) return;
    const uint32_t number = next - waiting;
    const Mp4File::Sample& sample = content.samples[number];
    if (sample.size > bytes.get(Ring::Used) || bytes.get(Ring::Read) >= bytes.get(Ring::Total) ||
        !valid(ctx, bytes.get(Ring::Buffer), bytes.get(Ring::Total))) {
        return;
    }
    std::vector<uint8_t> data(sample.size);
    in_ring(bytes, bytes.get(Ring::Read), sample.size, [&](uint32_t address, uint32_t from, uint32_t count) {
        ctx->mem->read_block(address, data.data() + from, count);
    });
    const uint32_t buffer = ctx->mem->read_u32(au + 16);
    const bool own_memory = valid(ctx, buffer, sample.size);
    if (kind == kSound && !own_memory) return;
    bytes.take(sample.size);
    slots.take(1);
    if (own_memory) ctx->mem->write_block(buffer, data.data(), data.size());
    if (kind == kVideo) {
        const bool starts = std::exchange(place->movie->jumped[track.address], false) || sample.sync;
        store_avc_data(buffer, media::avc_access_unit(content, data, starts));
    } else {
        g_channels = content.channels;
    }
    write_au(ctx, au, content.to_clock(sample.shown_at), content.to_clock(sample.decoded_at), sample.size);
    write_sample_info(ctx, info, content, number);
    finish(ctx, 0, kGetMicroseconds);
}
void sceMp4GetAvcAu(CpuContext* ctx) { get_access_unit(ctx, kVideo); }
void sceMp4GetAacAu(CpuContext* ctx) { get_access_unit(ctx, kSound); }

// ---- Sound

void sceMp4AacDecodeInitResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4AacDecodeTermResource(CpuContext* ctx) {
    g_sound.clear();
    ctx->r[2] = 0;
}
void sceMp4AacDecodeInit(CpuContext* ctx) {
    ctx->r[2] = kInvalidValue;
    if (!valid(ctx, ctx->r[4], 4)) return;
    ctx->mem->write_u32(ctx->r[4], 0);
    g_sound.erase(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceMp4AacDecodeExit(CpuContext* ctx) {
    g_sound.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

/// (decoder, au, output, 1 for the first one, sample rate): gives 1024 samples in stereo.
void sceMp4AacDecode(CpuContext* ctx) {
    const uint32_t au = ctx->r[5], out = ctx->r[6];
    ctx->r[2] = kInvalidValue;
    if (!valid(ctx, au, kAuBytes) || !valid(ctx, out, kFrameSamples * 4)) return;
    const uint32_t buffer = ctx->mem->read_u32(au + 16), bytes = ctx->mem->read_u32(au + 20);
    std::vector<int16_t> samples;
    bool good = bytes != 0 && valid(ctx, buffer, bytes);
    if (good) {
        try {
            auto& decoder = g_sound[ctx->r[4]];
            if (!decoder || ctx->r[7] != 0) {
                decoder = std::make_unique<media::AacDecoder>(ctx->r[8], std::clamp(g_channels, 1u, 2u), false);
            }
            good = decoder->decode({ctx->mem->host_ptr(buffer, bytes), bytes}, samples);
        } catch (const std::runtime_error&) { // a sample rate that AAC does not have
            good = false;
        }
    }
    if (good) ctx->mem->write_block(out, samples.data(), std::min<size_t>(samples.size() * 2, kFrameSamples * 4));
    finish(ctx, good ? 0 : kAacFailed, kAacMicroseconds);
}

} // namespace

void register_sce_mp4(nid::NidRegistry& reg) {
    forget_everything();
    reg.register_by_name("sceMp4", "sceMp4Init", &sceMp4Init, true);
    reg.register_by_name("sceMp4", "sceMp4Finish", &sceMp4Init, true);
    reg.register_by_name("sceMp4", "sceMp4Create", &sceMp4Create, true);
    reg.register_by_name("sceMp4", "sceMp4Delete", &sceMp4Delete, true);
    reg.register_by_name("sceMp4", "sceMp4GetMovieInfo", &sceMp4GetMovieInfo, true);
    reg.register_by_name("sceMp4", "sceMp4GetNumberOfSpecificTrack", &sceMp4GetNumberOfSpecificTrack, true);
    reg.register_by_name("sceMp4", "sceMp4RegistTrack", &sceMp4RegistTrack, true);
    reg.register_by_name("sceMp4", "sceMp4UnregistTrack", &sceMp4UnregistTrack, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufQueryMemSize", &sceMp4TrackSampleBufQueryMemSize, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufConstruct", &sceMp4TrackSampleBufConstruct, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufDestruct", &sceMp4TrackSampleBufDestruct, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufFlush", &sceMp4TrackSampleBufFlush, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufAvailableSize", &sceMp4TrackSampleBufAvailableSize, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufPut", &sceMp4TrackSampleBufPut, true);
    reg.register_by_name("sceMp4", "sceMp4PutSampleNum", &sceMp4PutSampleNum, true);
    reg.register_by_name("sceMp4", "sceMp4GetSampleInfo", &sceMp4GetSampleInfo, true);
    reg.register_by_name("sceMp4", "sceMp4SearchSyncSampleNum", &sceMp4SearchSyncSampleNum, true);
    reg.register_by_name("sceMp4", "sceMp4GetAvcTrackInfoData", &sceMp4GetAvcTrackInfoData, true);
    reg.register_by_name("sceMp4", "sceMp4GetAacTrackInfoData", &sceMp4GetAacTrackInfoData, true);
    reg.register_by_name("sceMp4", "sceMp4InitAu", &sceMp4InitAu, true);
    reg.register_by_name("sceMp4", "sceMp4GetAvcAu", &sceMp4GetAvcAu, true);
    reg.register_by_name("sceMp4", "sceMp4GetAacAu", &sceMp4GetAacAu, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeInitResource", &sceMp4AacDecodeInitResource, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeTermResource", &sceMp4AacDecodeTermResource, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeInit", &sceMp4AacDecodeInit, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeExit", &sceMp4AacDecodeExit, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecode", &sceMp4AacDecode, true);
}

} // namespace anypsp::prx
