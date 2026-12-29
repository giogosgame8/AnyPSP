// sceAudiocodec: decodes single frames of ATRAC3plus, ATRAC3 and MP3 on the Media Engine.
// sceAtrac3plus and sceMp3 have their own implementations; this one is for programs that call the
// decoders directly. What each call writes into the context follows recordings from hardware
// (pspautotests audio/audiocodec).
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAtrac/atrac_codec.hpp"
#include "libs/prx/sceAtrac/atrac_context.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceMedia/media_engine.hpp"
#include "libs/prx/sceMp3/mp3_frame.hpp"
#include "media/decoders.hpp"
#include "minimp3.h"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

enum Codec : uint32_t { kAtrac3Plus = 0x1000, kAtrac3 = 0x1001, kMp3 = 0x1002, kAac = 0x1003 };

// Offsets in the context.
constexpr uint32_t kMagic = 0x00, kError = 0x08, kEdram = 0x0C, kNeededMemory = 0x10, kInitialized = 0x14;
constexpr uint32_t kInput = 0x18, kBytesRead = 0x1C, kOutput = 0x20, kBytesWritten = 0x24, kFormat = 0x28;
constexpr uint32_t kEdramBase = 0x68, kContextBytes = 0x80;
constexpr uint32_t kPlusHeadered = 0x30, kPlusRate = 0x34, kPlusChannels = 0x3C, kPlusFrameBytes = 0x40;
constexpr uint32_t kPlusKilobits = 0x44, kPlusOutputChannels = 0x48;
constexpr uint32_t kAt3Rate = 0x2C, kAt3ChannelBytes = 0x30, kAt3OutputChannels = 0x34;
constexpr uint32_t kMp3Channels = 0x30, kMp3Granules = 0x34, kMp3Version = 0x38;

constexpr uint32_t kMagicValue = 0x05100601;
constexpr uint32_t kEdramAddress = 0x18EAC0, kEdramStart = 0x18EA90; // in the Media Engine's memory
constexpr uint32_t kUnknownVersion = 9999;

constexpr uint32_t kDecoderError = 0x807F00FDu; // details are in the context
constexpr uint32_t kBadParameter = 0x807F00FFu;
constexpr uint32_t kUnknownCodec = 0x80000004u;

constexpr uint64_t kSetupMicroseconds = 200, kDecodeMicroseconds = 1500;

struct Decoder {
    std::unique_ptr<AtracCodec> atrac;
    mp3dec_t mp3{};
    std::unique_ptr<media::AacDecoder> aac;
    uint32_t frames = 0; ///< decoded AAC frames
    bool started = false; ///< the first ATRAC3plus frame gives no output
};

GuestMemory* g_owner = nullptr;
uint32_t g_media_engine_mode = kMediaEngineOfGames;
std::unordered_map<uint32_t, Decoder> g_decoders; // by address of the context

bool readable(GuestMemory* mem, uint32_t address, size_t size) {
    if (!mem || address == 0u) return false;
    try {
        mem->host_ptr(address, size);
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}

/// The context a call works on.
struct Context {
    CpuContext* cpu;
    uint32_t address;

    uint32_t get(uint32_t offset) const { return cpu->mem->read_u32(address + offset); }
    uint8_t byte(uint32_t offset) const { return cpu->mem->read_u8(address + offset); }
    void set(uint32_t offset, uint32_t value) const { cpu->mem->write_u32(address + offset, value); }

    void done(uint32_t result, uint64_t microseconds = kSetupMicroseconds) const {
        if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(cpu, microseconds);
        cpu->r[2] = result;
    }
    void fail(uint32_t error) const {
        set(kError, error);
        done(kDecoderError);
    }
    void decoded(uint32_t read, uint32_t written) const {
        set(kError, 0u);
        set(kBytesRead, read);
        set(kBytesWritten, written);
        done(0u, kDecodeMicroseconds);
    }
    void decode_failed(uint32_t error) const {
        set(kBytesRead, 0u);
        set(kBytesWritten, 0u);
        fail(error);
    }
};

bool open(CpuContext* cpu, Context& context) {
    context = {cpu, cpu->r[4]};
    if (!readable(cpu->mem, context.address, kContextBytes)) {
        cpu->r[2] = kBadParameter;
        return false;
    }
    if (g_owner != cpu->mem) {
        g_decoders.clear();
        g_owner = cpu->mem;
    }
    return true;
}

/// The two format bytes of ATRAC3plus.
struct PlusFormat {
    uint32_t rate = 0, channels = 0, frame_bytes = 0;

    PlusFormat(uint8_t first, uint8_t second)
        : rate(std::array<uint32_t, 8>{32000, 44100, 48000}[first >> 5]), channels((first >> 2) & 7u),
          frame_bytes((((first & 3u) << 8) | second) * 8u + 8u) {}
};

PlusFormat plus_format(const Context& context) { return {context.byte(kFormat), context.byte(kFormat + 1u)}; }

/// What the ATRAC3 parameter stands for. Only `channel_bytes` is known of some.
struct Atrac3Format {
    uint32_t parameter, channel_bytes;
    uint32_t frame_bytes, channels;
    bool joint_stereo;
};

const Atrac3Format* atrac3_format(uint32_t parameter) {
    static constexpr std::array<Atrac3Format, 10> kFormats{{
        {0x00, 0x100, 0x200, 2, false},
        {0x03, 0xD4, 0x1A8, 2, false},
        {0x04, 0xC0, 0x180, 2, false},
        {0x06, 0x98, 0x130, 2, false},
        {0x09, 0x88, 0x110, 2, false},
        {0x0B, 0x60, 0xC0, 2, true},
        {0x0C, 0x44, 0x88, 2, true},
        {0x0D, 0x30, 0x60, 2, true},
        {0x0E, 0xC0, 0xC0, 1, false},
        {0x0F, 0x98, 0x98, 1, false},
    }};
    const auto found = std::find_if(kFormats.begin(), kFormats.end(),
                                    [&](const Atrac3Format& format) { return format.parameter == parameter; });
    return found == kFormats.end() ? nullptr : &*found;
}

void sceAudiocodecCheckNeedMem(CpuContext* cpu) {
    Context context{};
    if (!open(cpu, context)) return;
    static constexpr std::array<uint32_t, 8> kPlusMemory{0,       0x4340,  0x7BC0,  0xBE40,
                                                         0x100C0, 0x17BC0, 0x1BE40, 0x1F6C0};
    uint32_t needed = 0;
    switch (cpu->r[5]) {
    case kAtrac3Plus: {
        const auto format = plus_format(context);
        context.set(kMagic, kMagicValue);
        if (format.rate == 0u) {
            context.set(kPlusChannels, format.channels);
            context.done(kDecoderError);
            return;
        }
        context.set(kPlusRate, format.rate);
        context.set(kPlusFrameBytes, format.frame_bytes);
        if (format.channels == 0u) {
            context.fail(0x20Fu);
            return;
        }
        context.set(kPlusChannels, format.channels);
        needed = kPlusMemory[format.channels];
        break;
    }
    case kAtrac3: needed = 0x3DE0u; break;
    case kMp3: needed = 0x3B68u; break;
    case kAac: needed = 0x658Cu; break;
    case 0x1004u: cpu->r[2] = kBadParameter; return;
    case 0x1005u:
        context.set(kNeededMemory, 0x80000003u);
        cpu->r[2] = 0u;
        return;
    default: cpu->r[2] = kUnknownCodec; return;
    }
    context.set(kMagic, kMagicValue);
    context.set(kNeededMemory, needed);
    context.done(0u);
}

void sceAudiocodecGetEDRAM(CpuContext* cpu) {
    Context context{};
    if (!open(cpu, context)) return;
    context.set(kEdram, kEdramAddress);
    context.set(kEdramBase, kEdramStart);
    context.done(0u);
}

void sceAudiocodecReleaseEDRAM(CpuContext* cpu) {
    Context context{};
    if (!open(cpu, context)) return;
    context.set(kEdram, 0u);
    context.set(kEdramBase, 0u);
    g_decoders.erase(context.address);
    context.done(0u);
}

void init_plus(const Context& context, bool mono) {
    static constexpr std::array<uint32_t, 8> kOutputChannels{0, 2, 2, 3, 4, 6, 7, 8};
    constexpr uint32_t kMaxFrameBytes = 0x1000;
    const auto format = plus_format(context);
    if (format.rate == 0u) return context.done(kDecoderError);
    if (mono && format.channels != 1u) return context.done(kBadParameter);
    if (format.channels == 0u) return context.fail(0x202u);
    context.set(kPlusOutputChannels, mono ? 1u : kOutputChannels[format.channels]);
    if (format.rate == 32000u) return context.fail(0x201u);
    if (format.frame_bytes > kMaxFrameBytes) return context.fail(0x203u);
    context.set(kPlusKilobits, static_cast<uint32_t>(uint64_t{format.frame_bytes} * 8u * format.rate / 2048000u));
    if (context.get(kInitialized) != 1u) return context.fail(0x8001u);
    auto& decoder = g_decoders[context.address] = {};
    decoder.atrac = AtracCodec::create(true, static_cast<int>(format.channels), kMaxFrameBytes, false);
    context.done(0u);
}

void init_atrac3(const Context& context, bool mono) {
    const auto* format = atrac3_format(context.get(kFormat));
    if (!format) return context.fail(0x186u);
    if (mono && format->channels != 1u) return context.done(kBadParameter);
    context.set(kAt3Rate, 44100u);
    context.set(kAt3ChannelBytes, format->channel_bytes);
    if (format->channels == 1u) context.set(kAt3OutputChannels, mono ? 1u : 2u);
    auto& decoder = g_decoders[context.address] = {};
    decoder.atrac = AtracCodec::create(false, static_cast<int>(format->channels), format->frame_bytes,
                                       format->joint_stereo);
    context.done(0u);
}

void init(CpuContext* cpu, bool mono) {
    Context context{};
    if (!open(cpu, context)) return;
    switch (cpu->r[5]) {
    case kAtrac3Plus: init_plus(context, mono); return;
    case kAtrac3: init_atrac3(context, mono); return;
    case kMp3:
        context.set(kMp3Version, kUnknownVersion);
        if (mono) break;
        mp3dec_init(&(g_decoders[context.address] = {}).mp3);
        context.done(0u);
        return;
    case kAac: {
        static constexpr std::array<uint32_t, 9> kRates{8000,  11025, 16000, 22050, 24000,
                                                        32000, 44100, 48000, 96000};
        if (mono || std::find(kRates.begin(), kRates.end(), context.get(kFormat)) == kRates.end()) break;
        // The menu's video player sets these for longer input frames and room for twice the samples.
        const bool flagged = context.byte(0x2Cu) != 0u || context.byte(0x2Du) != 0u;
        const bool refused = flagged && g_media_engine_mode != kMediaEngineOfMenu;
        if (!refused) {
            auto& decoder = g_decoders[context.address] = {};
            decoder.aac = std::make_unique<media::AacDecoder>(context.get(kFormat), 2, false);
        }
        context.done(refused ? kBadParameter : 0u);
        return;
    }
    default: cpu->r[2] = kUnknownCodec; return;
    }
    cpu->r[2] = kBadParameter;
}
void sceAudiocodecInit(CpuContext* cpu) { init(cpu, false); }
void sceAudiocodecInitMonoOut(CpuContext* cpu) { init(cpu, true); }

/// Reads the MP3 frame header into the context. Null when there is none.
std::optional<Mp3FrameHeader> read_mp3_header(const Context& context) {
    const uint32_t input = context.get(kInput);
    std::optional<Mp3FrameHeader> header;
    if (readable(context.cpu->mem, input, 4u)) header = Mp3FrameHeader::parse(context.cpu->mem->host_ptr(input, 4u));
    if (header && !header->valid()) header.reset();
    if (!header) {
        context.set(0x2Cu, UINT32_MAX);
        for (uint32_t offset = kMp3Version; offset < kEdramBase; offset += 4u) context.set(offset, UINT32_MAX);
        return header;
    }
    const std::array<uint32_t, 11> values{header->mpeg1() ? 1u : 0u, 4u - header->layer, header->has_checksum,
                                          header->bitrate_index,     header->rate_index, header->padding,
                                          header->private_bit,       header->channel_mode, header->mode_extension,
                                          header->copyright,         header->original};
    for (uint32_t i = 0; i < values.size(); ++i) context.set(kMp3Version + i * 4u, values[i]);
    return header;
}

void sceAudiocodecGetInfo(CpuContext* cpu) {
    Context context{};
    if (!open(cpu, context)) return;
    if (cpu->r[5] == kMp3 && !read_mp3_header(context)) context.fail(static_cast<uint32_t>(-2));
    else context.done(0u);
}

/// How many bytes of samples a frame gives.
void sceAudiocodecGetOutputBytes(CpuContext* cpu) {
    Context context{};
    if (!open(cpu, context)) return;
    uint32_t bytes = 0;
    switch (cpu->r[5]) {
    case kAtrac3Plus: bytes = context.get(kPlusOutputChannels) * 0x1000u; break;
    case kAtrac3: bytes = context.get(kAt3OutputChannels) == 1u ? 0x800u : 0x1000u; break;
    case kMp3:
        if (context.get(kMp3Version) == kUnknownVersion) {
            context.fail(static_cast<uint32_t>(-21));
            return;
        }
        bytes = context.get(kMp3Version) == 1u ? 0x1200u : 0x900u;
        break;
    case kAac: bytes = context.byte(0x2Du) != 0u ? 0x2000u : 0x1000u; break;
    default: cpu->r[2] = kUnknownCodec; return;
    }
    if (readable(cpu->mem, cpu->r[6], 4u)) cpu->mem->write_u32(cpu->r[6], bytes);
    cpu->r[2] = 0u;
}

void write_samples(const Context& context, const std::vector<int16_t>& pcm) {
    const uint32_t output = context.get(kOutput);
    const size_t bytes = pcm.size() * sizeof(int16_t);
    if (readable(context.cpu->mem, output, bytes)) context.cpu->mem->write_block(output, pcm.data(), bytes);
}

void decode_plus(const Context& context, Decoder& decoder) {
    const auto* mem = context.cpu->mem;
    uint32_t input = context.get(kInput), header_bytes = 0;
    auto format = plus_format(context);
    if (context.get(kPlusHeadered) != 0u) {
        header_bytes = 8;
        if (!readable(context.cpu->mem, input, header_bytes) || mem->read_u8(input) != 0x0Fu ||
            mem->read_u8(input + 1u) != 0xD0u)
            return context.decode_failed(0x211u);
        const PlusFormat given(mem->read_u8(input + 2u), mem->read_u8(input + 3u));
        if (given.channels != format.channels) return context.decode_failed(0x213u);
        format = given;
        input += header_bytes;
    }
    std::vector<int16_t> pcm;
    const int channels = context.get(kPlusOutputChannels) == 1u ? 1 : 2;
    if (!decoder.atrac || format.frame_bytes > decoder.atrac->frame_bytes() ||
        !readable(context.cpu->mem, input, format.frame_bytes) ||
        decoder.atrac->decode(context.cpu->mem->host_ptr(input, format.frame_bytes), channels, pcm,
                              format.frame_bytes) != AtracCodec::Status::Ok)
        return context.decode_failed(0x20Au);
    if (!decoder.started) {
        decoder.started = true;
        pcm.clear();
    }
    write_samples(context, pcm);
    context.decoded(header_bytes + format.frame_bytes, static_cast<uint32_t>(pcm.size() * sizeof(int16_t)));
}

void decode_atrac3(const Context& context, Decoder& decoder) {
    const auto* format = atrac3_format(context.get(kFormat));
    const uint32_t input = context.get(kInput);
    if (!format || !decoder.atrac || decoder.atrac->frame_bytes() != format->frame_bytes ||
        !readable(context.cpu->mem, input, format->frame_bytes))
        return context.decode_failed(0x182u);
    const int channels = format->channels == 1u && context.get(kAt3OutputChannels) != 2u ? 1 : 2;
    std::vector<int16_t> pcm;
    const auto status = decoder.atrac->decode(context.cpu->mem->host_ptr(input, format->frame_bytes), channels, pcm);
    if (status != AtracCodec::Status::Ok)
        return context.decode_failed(status == AtracCodec::Status::BadJointFrame ? 0x183u : 0x182u);
    write_samples(context, pcm);
    context.decoded(format->frame_bytes, static_cast<uint32_t>(pcm.size() * sizeof(int16_t)));
}

void decode_mp3(const Context& context, Decoder& decoder) {
    const auto header = read_mp3_header(context);
    const uint32_t input = context.get(kInput), limit = context.get(kFormat);
    if (!header) return context.decode_failed(static_cast<uint32_t>(-2));
    const uint32_t bytes = header->frame_bytes(), channels = header->channels();
    if ((limit != 0u && bytes > limit) || !readable(context.cpu->mem, input, bytes))
        return context.decode_failed(static_cast<uint32_t>(-2));
    std::array<mp3d_sample_t, MINIMP3_MAX_SAMPLES_PER_FRAME> samples{};
    mp3dec_frame_info_t info{};
    // A frame that needs data from before the first one stays silent.
    if (mp3dec_decode_frame(&decoder.mp3, context.cpu->mem->host_ptr(input, bytes), static_cast<int>(bytes),
                            samples.data(), &info) <= 0)
        samples.fill(0);
    std::vector<int16_t> pcm(size_t{header->samples()} * 2u);
    for (size_t i = 0; i < header->samples(); ++i) {
        pcm[2u * i] = samples[i * channels];
        pcm[2u * i + 1u] = samples[i * channels + channels - 1u];
    }
    write_samples(context, pcm);
    context.set(kMp3Channels, channels);
    context.set(kMp3Granules, header->mpeg1() ? 2u : 1u);
    context.decoded(bytes, static_cast<uint32_t>(pcm.size() * sizeof(int16_t)));
}

void decode_aac(const Context& context, Decoder& decoder) {
    constexpr uint32_t kSilentFrames = 2; // the first ones give no output
    const uint32_t longest_frame = context.byte(0x2Cu) != 0u ? 0x609u : 0x600u;
    const uint32_t input = context.get(kInput);
    auto& mem = *context.cpu->mem;
    std::vector<uint8_t> data(longest_frame);
    if (decoder.aac && readable(&mem, input, longest_frame)) mem.read_block(input, data.data(), data.size());
    std::vector<int16_t> pcm;
    const size_t bytes = decoder.aac ? decoder.aac->decode_first(data, pcm) : 0;
    if (bytes == 0) pcm.assign(2048, 0); // a damaged frame stays silent
    else if (decoder.frames < kSilentFrames) pcm.clear();
    if (bytes != 0) ++decoder.frames;
    write_samples(context, pcm);
    context.decoded(static_cast<uint32_t>(bytes), static_cast<uint32_t>(pcm.size() * sizeof(int16_t)));
}

void sceAudiocodecDecode(CpuContext* cpu) {
    Context context{};
    if (!open(cpu, context)) return;
    if (cpu->r[5] < kAtrac3Plus || cpu->r[5] > kAac) {
        cpu->r[2] = kUnknownCodec;
        return;
    }
    const auto found = g_decoders.find(context.address);
    if (found == g_decoders.end()) context.decode_failed(0x8001u);
    else if (cpu->r[5] == kAtrac3Plus) decode_plus(context, found->second);
    else if (cpu->r[5] == kAtrac3) decode_atrac3(context, found->second);
    else if (cpu->r[5] == kMp3) decode_mp3(context, found->second);
    else decode_aac(context, found->second);
}

} // namespace

uint32_t media_engine_mode() { return g_media_engine_mode; }
void set_media_engine_mode(uint32_t mode) { g_media_engine_mode = mode; }

void reset_audiocodec() {
    g_media_engine_mode = kMediaEngineOfGames;
    g_decoders.clear();
    g_owner = nullptr;
}

void register_sce_audiocodec(nid::NidRegistry& reg) {
    // Some modules import the library under a shortened name.
    reg.register_handler("sceAudiocodec", 0x70A703F8u, "sceAudiocodecDecode", &sceAudiocodecDecode, true);
    reg.register_handler("sceAudiocodec", 0x5B37EB1Du, "sceAudiocodecInit", &sceAudiocodecInit, true);
    reg.register_handler("sceAudiocodec", 0x8ACA11D5u, "sceAudiocodecGetInfo", &sceAudiocodecGetInfo, true);
    reg.register_handler("sceAudiocodec", 0x3A20A200u, "sceAudiocodecGetEDRAM", &sceAudiocodecGetEDRAM, true);
    reg.register_handler("sceAudiocodec", 0x29681260u, "sceAudiocodecReleaseEDRAM", &sceAudiocodecReleaseEDRAM, true);
    reg.register_handler("sceAudiocodec", 0x9D3F790Cu, "sceAudiocodecCheckNeedMem", &sceAudiocodecCheckNeedMem, true);
    reg.register_handler("sceAudiocodec", 0x59176A0Fu, "sceAudiocodecAlcExtendParameter", &sceAudiocodecGetOutputBytes, true);
    reg.register_handler("sceAudiocodec", 0x3DD7EE1Au, "sceAudiocodecInitMonoOut", &sceAudiocodecInitMonoOut, true);
    reg.register_handler("sceAudioc", 0x70A703F8u, "sceAudiocodecDecode", &sceAudiocodecDecode, true);
    reg.register_handler("sceAudioc", 0x5B37EB1Du, "sceAudiocodecInit", &sceAudiocodecInit, true);
    reg.register_handler("sceAudioc", 0x8ACA11D5u, "sceAudiocodecGetInfo", &sceAudiocodecGetInfo, true);
    reg.register_handler("sceAudioc", 0x3A20A200u, "sceAudiocodecGetEDRAM", &sceAudiocodecGetEDRAM, true);
    reg.register_handler("sceAudioc", 0x29681260u, "sceAudiocodecReleaseEDRAM", &sceAudiocodecReleaseEDRAM, true);
    reg.register_handler("sceAudioc", 0x9D3F790Cu, "sceAudiocodecCheckNeedMem", &sceAudiocodecCheckNeedMem, true);
    reg.register_handler("sceAudioc", 0x59176A0Fu, "sceAudiocodecAlcExtendParameter", &sceAudiocodecGetOutputBytes, true);
    reg.register_handler("sceAudioc", 0x3DD7EE1Au, "sceAudiocodecInitMonoOut", &sceAudiocodecInitMonoOut, true);
}

} // namespace anypsp::prx
