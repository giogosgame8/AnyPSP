#include "media/mp4_file.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace anypsp::media {
namespace {

constexpr uint32_t type_of(const char (&name)[5]) {
    uint32_t type = 0;
    for (int i = 0; i < 4; ++i) type = type << 8 | static_cast<uint8_t>(name[i]);
    return type;
}

/// Big-endian numbers one after another. Reading behind the end gives zeros and sets `failed`.
class Reader {
public:
    explicit Reader(std::span<const uint8_t> data) : data_(data) {}
    size_t left() const { return data_.size() - at_; }
    bool failed() const { return failed_; }
    std::span<const uint8_t> take(size_t bytes) {
        if (bytes > left()) {
            failed_ = true;
            at_ = data_.size();
            return {};
        }
        at_ += bytes;
        return data_.subspan(at_ - bytes, bytes);
    }
    void skip(size_t bytes) { take(bytes); }
    uint64_t get(size_t bytes) {
        uint64_t value = 0;
        for (const uint8_t byte : take(bytes)) value = value << 8 | byte;
        return value;
    }
    uint32_t u32() { return static_cast<uint32_t>(get(4)); }

private:
    std::span<const uint8_t> data_;
    size_t at_ = 0;
    bool failed_ = false;
};

/// Calls `use(type, content)` for each box in `data`.
template <typename Use> void for_each_box(std::span<const uint8_t> data, Use use) {
    Reader reader(data);
    while (reader.left() >= 8) {
        uint64_t size = reader.u32(), header = 8;
        const uint32_t type = reader.u32();
        if (size == 1) {
            size = reader.get(8);
            header = 16;
        } else if (size == 0) { // up to the end
            size = reader.left() + header;
        }
        if (size < header || size - header > reader.left()) return;
        use(type, reader.take(static_cast<size_t>(size - header)));
    }
}

/// The tables of a track, before they are put together.
struct Tables {
    std::span<const uint8_t> durations, shown, chunks, sizes, offsets, sync;
    bool long_offsets = false;
};

/// The clock of `mvhd` and `mdhd`, which begin alike.
void read_clock(std::span<const uint8_t> box, uint32_t& scale, uint64_t& duration) {
    Reader reader(box);
    const size_t word = reader.get(1) == 1 ? 8 : 4;
    reader.skip(3 + 2 * word); // flags, when it was made and changed
    scale = reader.u32();
    duration = reader.get(word);
}

/// `avcC`: how long the lengths are, and the parameter sets.
void read_avc_setup(std::span<const uint8_t> box, Mp4File::Track& track) {
    Reader reader(box);
    reader.skip(4);
    track.length_bytes = static_cast<uint32_t>(reader.get(1) & 3u) + 1;
    for (const uint8_t mask : {uint8_t{31}, uint8_t{255}}) {
        for (auto count = reader.get(1) & mask; count > 0; --count) {
            const auto set = reader.take(static_cast<size_t>(reader.get(2)));
            if (set.empty()) return;
            track.parameter_sets.insert(track.parameter_sets.end(), {0, 0, 0, 1});
            track.parameter_sets.insert(track.parameter_sets.end(), set.begin(), set.end());
        }
    }
}

/// `stsd`: what kind of data the track has.
void read_format(std::span<const uint8_t> box, Mp4File::Track& track) {
    if (box.size() < 8) return;
    bool first = true;
    for_each_box(box.subspan(8), [&](uint32_t type, std::span<const uint8_t> entry) {
        if (!std::exchange(first, false)) return;
        constexpr size_t kVideoFields = 78, kSoundFields = 28;
        if (type == type_of("avc1") && entry.size() >= kVideoFields) {
            track.kind = Mp4File::Track::Kind::Avc;
            for_each_box(entry.subspan(kVideoFields), [&](uint32_t inner, std::span<const uint8_t> setup) {
                if (inner == type_of("avcC")) read_avc_setup(setup, track);
            });
        } else if (type == type_of("mp4a") && entry.size() >= kSoundFields) {
            track.kind = Mp4File::Track::Kind::Aac;
            track.channels = static_cast<uint32_t>(entry[16]) << 8 | entry[17];
        }
    });
}

/// Puts the tables together. False when they do not fit each other.
bool read_samples(const Tables& tables, std::vector<Mp4File::Sample>& samples) {
    constexpr uint32_t kMostSamples = 1u << 22; // more than a day of video
    Reader sizes(tables.sizes);
    sizes.skip(4);
    const uint32_t same_size = sizes.u32(), count = sizes.u32();
    if (sizes.failed() || count > kMostSamples || (same_size == 0 && sizes.left() / 4 < count)) return false;
    samples.resize(count);
    for (auto& sample : samples) sample.size = same_size ? same_size : sizes.u32();

    Reader durations(tables.durations);
    durations.skip(4);
    int64_t time = 0;
    size_t at = 0;
    for (uint32_t runs = durations.u32(); runs > 0 && !durations.failed(); --runs) {
        const uint32_t length = durations.u32(), duration = durations.u32();
        for (uint32_t i = 0; i < length && at < count; ++i, ++at) {
            samples[at].duration = duration;
            samples[at].decoded_at = samples[at].shown_at = time;
            time += duration;
        }
    }
    for (; at < count; ++at) samples[at].decoded_at = samples[at].shown_at = time;

    Reader shown(tables.shown);
    shown.skip(4);
    at = 0;
    for (uint32_t runs = tables.shown.empty() ? 0 : shown.u32(); runs > 0 && !shown.failed(); --runs) {
        const uint32_t length = shown.u32();
        const auto later = static_cast<int32_t>(shown.u32());
        for (uint32_t i = 0; i < length && at < count; ++i, ++at) samples[at].shown_at += later;
    }

    if (!tables.sync.empty()) {
        for (auto& sample : samples) sample.sync = false;
        Reader sync(tables.sync);
        sync.skip(4);
        for (uint32_t left = sync.u32(); left > 0 && !sync.failed(); --left) {
            const uint32_t number = sync.u32(); // from 1 on
            if (number >= 1 && number <= count) samples[number - 1].sync = true;
        }
    }

    // Each entry says how many samples the chunks from its first one on have.
    Reader chunks(tables.chunks), offsets(tables.offsets);
    chunks.skip(4);
    offsets.skip(4);
    const uint32_t chunk_count = offsets.u32();
    uint32_t entries = chunks.u32(), next_first = entries ? chunks.u32() : 0, per_chunk = 0;
    at = 0;
    for (uint32_t chunk = 1; chunk <= chunk_count && at < count; ++chunk) {
        while (entries > 0 && chunk >= next_first) {
            per_chunk = chunks.u32();
            chunks.skip(4);
            if (--entries > 0) next_first = chunks.u32();
        }
        uint64_t offset = offsets.get(tables.long_offsets ? 8 : 4);
        if (offsets.failed() || chunks.failed()) return false;
        for (uint32_t i = 0; i < per_chunk && at < count; ++i, ++at) {
            samples[at].offset = offset;
            offset += samples[at].size;
        }
    }
    return at == count;
}

std::optional<Mp4File::Track> read_track(std::span<const uint8_t> box) {
    Mp4File::Track track;
    Tables tables;
    for_each_box(box, [&](uint32_t type, std::span<const uint8_t> media) {
        if (type != type_of("mdia")) return;
        for_each_box(media, [&](uint32_t part, std::span<const uint8_t> content) {
            if (part == type_of("mdhd")) read_clock(content, track.time_scale, track.duration);
            if (part != type_of("minf")) return;
            for_each_box(content, [&](uint32_t info, std::span<const uint8_t> table) {
                if (info != type_of("stbl")) return;
                for_each_box(table, [&](uint32_t kind, std::span<const uint8_t> data) {
                    switch (kind) {
                    case type_of("stsd"): read_format(data, track); break;
                    case type_of("stts"): tables.durations = data; break;
                    case type_of("ctts"): tables.shown = data; break;
                    case type_of("stsc"): tables.chunks = data; break;
                    case type_of("stsz"): tables.sizes = data; break;
                    case type_of("stss"): tables.sync = data; break;
                    case type_of("co64"): tables.long_offsets = true; [[fallthrough]];
                    case type_of("stco"): tables.offsets = data; break;
                    default: break;
                    }
                });
            });
        });
    });
    if (track.kind != Mp4File::Track::Kind::Other && !read_samples(tables, track.samples)) return std::nullopt;
    return track;
}

} // namespace

const Mp4File::Track* Mp4File::find(Track::Kind kind) const {
    const auto it = std::find_if(tracks.begin(), tracks.end(), [&](const Track& track) { return track.kind == kind; });
    return it != tracks.end() ? &*it : nullptr;
}

std::optional<Mp4File> read_mp4_header(std::span<const uint8_t> moov) {
    Mp4File file;
    bool good = true;
    for_each_box(moov, [&](uint32_t type, std::span<const uint8_t> box) {
        if (type == type_of("mvhd")) read_clock(box, file.time_scale, file.duration);
        if (type != type_of("trak")) return;
        auto track = read_track(box);
        if (track) file.tracks.push_back(std::move(*track));
        else good = false;
    });
    if (!good || file.tracks.empty()) return std::nullopt;
    return file;
}

std::vector<uint8_t> avc_access_unit(const Mp4File::Track& track, std::span<const uint8_t> sample, bool starts) {
    std::vector<uint8_t> out;
    if (starts) out = track.parameter_sets;
    Reader reader(sample);
    while (reader.left() > track.length_bytes) {
        const auto size = static_cast<size_t>(reader.get(track.length_bytes));
        const auto part = reader.take(std::min(size, reader.left()));
        if (part.empty()) continue;
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

} // namespace anypsp::media
