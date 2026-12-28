#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAtrac/atrac_codec.hpp"
#include "libs/prx/sceAtrac/atrac_context.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceSasCore/sas_reverb.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

// sceSasCore: the PSP's 32-voice software mixer. The interface and error codes
// follow PSPSDK's pspsascore.h; envelope and ADPCM behavior follows public
// emulator documentation. ATRAC3 voices use the decoder of
// sceAtrac3plus.

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrAddress = 0x80420005u;
constexpr uint32_t kErrVoice = 0x80420010u;
constexpr uint32_t kErrNoiseClock = 0x80420011u;
constexpr uint32_t kErrPitch = 0x80420012u;
constexpr uint32_t kErrAdsrMode = 0x80420013u;
constexpr uint32_t kErrAdpcmSize = 0x80420014u;
constexpr uint32_t kErrPcmSize = 0x8042001Au;
constexpr uint32_t kErrLoopMode = 0x80420015u;
constexpr uint32_t kErrState = 0x80420016u;
constexpr uint32_t kErrVolume = 0x80420018u;
constexpr uint32_t kErrAdsrValue = 0x80420019u;
constexpr uint32_t kErrFxType = 0x80420020u;
constexpr uint32_t kErrFxFeedback = 0x80420021u;
constexpr uint32_t kErrFxDelay = 0x80420022u;
constexpr uint32_t kErrFxVolume = 0x80420023u;
constexpr uint32_t kErrAtracQueueFull = 0x80420042u;
constexpr uint32_t kErrMixMode = 0x80000004u;
constexpr uint32_t kErrNotInit = 0x80420100u;

constexpr uint64_t kMixMicroseconds = 100;

constexpr int32_t kVolumeMax = 0x1000;
constexpr int32_t kPitchBase = 0x1000;
constexpr int64_t kEnvelopeMax = 0x40000000;
constexpr uint32_t kVagBlockSamples = 28;
constexpr uint32_t kKeyOnDelay = 32; // samples until a voice starts
constexpr uint32_t kVoiceOffset = 0x14, kVoiceBytes = 0x38; // in the guest's SasCore

enum class Source { None, Vag, Pcm, Noise, Triangle, Steep, Atrac3 };
enum class Phase { Off, Attack, Decay, Sustain, Release };
enum Curve : int32_t { kLinearIncrease, kLinearDecrease, kLinearBent, kExponentDecrease, kExponentIncrease, kDirect };

struct Envelope {
    std::array<int32_t, 4> rate{}; // attack, decay, sustain, release
    std::array<int32_t, 4> curve{kLinearIncrease, kLinearDecrease, kLinearIncrease, kLinearDecrease};
    int64_t sustain_level = 0;
    int64_t height = 0;
    Phase phase = Phase::Off;

    void step() {
        if (phase == Phase::Off) return;
        const size_t i = static_cast<size_t>(phase) - 1u;
        const int64_t r = rate[i];
        const int64_t below_max = kEnvelopeMax - height;
        switch (curve[i]) {
        case kLinearIncrease: height += r; break;
        case kLinearDecrease: height -= r; break;
        case kLinearBent: height += height <= kEnvelopeMax * 3 / 4 ? r : r / 4; break;
        case kExponentDecrease: height += ((below_max * r) >> 32) - (r + 3) / 4; break;
        case kExponentIncrease: height += ((below_max * r) >> 32) + 0x4000; break;
        case kDirect: height = r; break;
        default: break;
        }
        switch (phase) {
        case Phase::Attack:
            if (height >= kEnvelopeMax || height < 0) { height = kEnvelopeMax; phase = Phase::Decay; }
            break;
        case Phase::Decay:
            if (height < sustain_level) phase = Phase::Sustain;
            break;
        case Phase::Sustain:
            if (height <= 0) phase = Phase::Release;
            break;
        case Phase::Release:
            if (height <= 0) phase = Phase::Off;
            break;
        default: break;
        }
        height = std::clamp<int64_t>(height, 0, kEnvelopeMax);
    }
};

/// An ATRAC3 track played by a voice. The program hands over the context of sceAtrac3plus and
/// adds the rest of the file piece by piece; one piece can wait in the context's second buffer.
struct AtracStream {
    static constexpr uint32_t kNoBuffer = 0xFFFFFFFFu; ///< the next piece can be added

    uint32_t context = 0;
    std::shared_ptr<AtracCodec> codec;
    uint32_t addr = 0, length = 0; // what is left of the piece being read
    std::vector<uint8_t> frame; // a frame can go on in the next piece
    std::vector<int16_t> pcm;
    size_t position = 0;

    static uint32_t field(size_t offset) { return atrac::kInfoOffset + static_cast<uint32_t>(offset); }

    void rewind() {
        addr = length = 0;
        frame.clear();
        pcm.clear();
        position = 0;
        if (codec) codec->flush();
    }

    /// Decodes the next frame. Returns false at the end or at a damaged frame.
    bool advance(GuestMemory& mem) {
        pcm.erase(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(position));
        position = 0;
        const uint32_t buffer = context + field(offsetof(AtracInfo, buffer));
        const uint32_t second = context + field(offsetof(AtracInfo, second_buffer));
        if (const uint32_t start = mem.read_u32(buffer)) {
            addr = start;
            length = mem.read_u32(context + field(offsetof(AtracInfo, stream_bytes)));
            mem.write_u32(buffer, 0u);
        }
        while (frame.size() < codec->frame_bytes()) {
            if (length == 0u) {
                const uint32_t next = mem.read_u32(second);
                if (next == kNoBuffer) return true; // silent until the program adds more
                length = mem.read_u32(context + field(offsetof(AtracInfo, second_buffer_bytes)));
                if (next == 0u || length == 0u) return false;
                addr = next;
                mem.write_u32(second, kNoBuffer);
            }
            const uint32_t count = std::min(length, codec->frame_bytes() - static_cast<uint32_t>(frame.size()));
            const size_t at = frame.size();
            frame.resize(at + count);
            mem.read_block(addr, frame.data() + at, count);
            addr += count;
            length -= count;
        }
        std::vector<int16_t> decoded;
        const bool good = codec->decode(frame.data(), 1, decoded) == AtracCodec::Status::Ok;
        frame.clear();
        pcm.insert(pcm.end(), decoded.begin(), decoded.end());
        return good;
    }
};

struct SasVoice {
    Source source = Source::None;
    uint32_t addr = 0;
    uint32_t length = 0; // bytes (VAG) or samples (PCM)
    int32_t loop_start = -1; // sample index (PCM); 0 = honor loop flags (VAG)
    int32_t parameter = 0; // noise clock or duty cycle
    AtracStream atrac;

    uint32_t cursor = 0; // next byte (VAG) or sample (PCM)
    uint32_t vag_loop = 0;
    std::array<int16_t, kVagBlockSamples> block{};
    uint32_t block_pos = kVagBlockSamples;
    int32_t history1 = 0, history2 = 0;
    bool loop_pending = false;
    bool drained = false;

    uint32_t delay = 0; // samples until the voice starts
    bool primed = false; // whether current and next are set
    int32_t current = 0, next = 0;
    uint32_t phase = 0; // 12-bit fraction between current and next
    uint32_t wave_phase = 0;
    uint32_t noise_state = 1;
    uint32_t noise_wait = 0;

    int32_t pitch = kPitchBase;
    int32_t left = kVolumeMax, right = kVolumeMax, send_left = kVolumeMax, send_right = kVolumeMax;
    bool on = false;
    bool playing = false;
    bool paused = false;
    Envelope envelope;

    void rewind() {
        cursor = vag_loop = 0;
        block_pos = kVagBlockSamples;
        history1 = history2 = 0;
        loop_pending = drained = false;
        primed = false;
        current = next = 0;
        phase = 0;
        wave_phase = 0;
        noise_state = 1;
        noise_wait = 0;
        atrac.rewind();
    }

    static bool readable(GuestMemory& mem, uint32_t address, size_t size) {
        try {
            mem.host_ptr(address, size);
            return true;
        } catch (const MemoryAccessError&) {
            return false;
        }
    }

    bool decode_vag_block(GuestMemory& mem) {
        // Only the first five are in use. The PSP has these values where the others would be, as
        // recordings of invalid data show.
        static constexpr int32_t kFilter[16][2] = {{0, 0},     {60, 0},  {115, -52}, {98, -55},
                                                   {122, -60}, {0, 0},   {0, 0},     {52, 0},
                                                   {55, -2},   {60, -125}, {0, 0},   {0, -91},
                                                   {0, 0},     {2, -216}, {125, 0},  {0, -151}};
        if (std::exchange(loop_pending, false)) cursor = vag_loop;
        if (length < 16u || cursor > length - 16u || !readable(mem, addr + cursor, 16u)) return false;
        const uint8_t* data = mem.host_ptr(addr + cursor, 16);
        const uint32_t shift = data[0] & 15u, filter = data[0] >> 4, flags = data[1];
        if (flags == 7u) return false;
        if (flags == 6u) vag_loop = cursor;
        if (flags == 3u && loop_start >= 0) loop_pending = true;
        const auto* f = kFilter[filter];
        for (uint32_t i = 0; i < kVagBlockSamples; ++i) {
            const uint32_t nibble = (data[2u + i / 2u] >> ((i & 1u) * 4u)) & 15u;
            const int32_t raw = static_cast<int16_t>(static_cast<uint16_t>(nibble << 12)) >> shift;
            const int32_t value = std::clamp(raw + ((history1 * f[0] + history2 * f[1]) >> 6), -32768, 32767);
            history2 = history1;
            history1 = value;
            block[i] = static_cast<int16_t>(value);
        }
        cursor += 16u;
        block_pos = 0;
        return true;
    }

    /// Next sample at the source's own rate. Sets `drained` at the end.
    int32_t next_source_sample(GuestMemory& mem) {
        if (drained) return 0;
        if (source == Source::Vag) {
            if (block_pos >= kVagBlockSamples && !decode_vag_block(mem)) { drained = true; return 0; }
            return block[block_pos++];
        }
        if (source == Source::Atrac3) {
            // The mixer reads ahead, so a frame is decoded a little before it is needed.
            if (atrac.pcm.size() - atrac.position <= kKeyOnDelay + 1u && !atrac.advance(mem)) drained = true;
            return atrac.position < atrac.pcm.size() ? atrac.pcm[atrac.position++] : 0;
        }
        if (cursor >= length) {
            if (loop_start < 0) { drained = true; return 0; }
            cursor = static_cast<uint32_t>(loop_start);
        }
        const uint32_t at = addr + 2u * cursor++;
        if (!readable(mem, at, 2u)) { drained = true; return 0; }
        return static_cast<int16_t>(mem.read_u16(at));
    }

    int32_t next_output_sample(GuestMemory& mem, uint32_t sample_rate) {
        switch (source) {
        case Source::Vag:
        case Source::Atrac3:
        case Source::Pcm: {
            if (!std::exchange(primed, true)) {
                // ADPCM starts from silence, the others from their first sample.
                current = source == Source::Vag ? 0 : next_source_sample(mem);
                next = next_source_sample(mem);
            }
            const int32_t value = current + (((next - current) * static_cast<int32_t>(phase)) >> 12);
            phase += static_cast<uint32_t>(pitch);
            while (phase >= static_cast<uint32_t>(kPitchBase)) {
                phase -= static_cast<uint32_t>(kPitchBase);
                current = next;
                next = next_source_sample(mem);
            }
            return value;
        }
        case Source::Noise:
            // The exact noise clock is undocumented: higher values change faster.
            if (noise_wait == 0) {
                noise_state = noise_state * 1103515245u + 12345u;
                noise_wait = 64u - static_cast<uint32_t>(parameter);
            }
            --noise_wait;
            return static_cast<int16_t>(noise_state >> 16);
        case Source::Triangle:
        case Source::Steep: {
            // For generated waves the pitch is a frequency in hertz.
            wave_phase += static_cast<uint32_t>((static_cast<uint64_t>(pitch) << 32) / sample_rate);
            const int64_t p = wave_phase >> 16; // 0..65535
            if (source == Source::Steep) return p * 100 < static_cast<int64_t>(parameter) * 65536 ? 32767 : -32768;
            return static_cast<int32_t>(std::min<int64_t>(p < 32768 ? p * 2 - 32768 : 98303 - p * 2, 32767));
        }
        default: return 0;
        }
    }
};

struct SasState {
    uint32_t grain = 256;
    uint32_t max_voices = 32;
    uint32_t output_mode = 0;
    uint32_t sample_rate = 44100;
    int32_t effect_type = -1;
    int32_t effect_delay = 0, effect_feedback = 0;
    int32_t effect_left = 0, effect_right = 0;
    SasReverb reverb;
    bool reverb_turn = true; // the effect gives a sample every second time
    bool dry = true, wet = false;
    uint32_t end_flags = 0xffffffffu;
    std::array<SasVoice, 32> voices{};
};

std::unordered_map<uint32_t, SasState> g_sas; // keyed by the guest's SceSasCore address

SasState* find_core(CpuContext* ctx) {
    const auto it = g_sas.find(ctx->r[4]);
    if (it == g_sas.end()) {
        ctx->r[2] = kErrNotInit;
        return nullptr;
    }
    ctx->r[2] = 0;
    return &it->second;
}

SasVoice* find_voice(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return nullptr;
    if (ctx->r[5] >= sas->voices.size()) {
        ctx->r[2] = kErrVoice;
        return nullptr;
    }
    return &sas->voices[ctx->r[5]];
}

bool mapped(CpuContext* ctx, uint32_t addr, size_t size) {
    if (!ctx->mem || addr == 0) return false;
    try {
        (void)ctx->mem->host_ptr(addr, size);
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}

bool valid_grain(uint32_t grain) { return grain >= 64u && grain <= 2048u && (grain & 31u) == 0u; }

void __sceSasInit(CpuContext* ctx) {
    const uint32_t core = ctx->r[4];
    if (core == 0 || (core & 0x3Fu) != 0) { ctx->r[2] = kErrAddress; return; }
    if (ctx->r[6] == 0 || ctx->r[6] > 32u || !valid_grain(ctx->r[5]) || ctx->r[7] > 1u || ctx->r[8] != 44100u) {
        // The SDK documents the limits but not a code for each of them.
        ctx->r[2] = ctx->r[6] == 0 || ctx->r[6] > 32u ? 0x80420002u : !valid_grain(ctx->r[5]) ? 0x80420001u
                    : ctx->r[7] > 1u ? 0x80420003u : 0x80420004u;
        return;
    }
    SasState state;
    state.grain = ctx->r[5];
    state.max_voices = ctx->r[6];
    state.output_mode = ctx->r[7];
    state.sample_rate = ctx->r[8];
    g_sas[core] = state;
    ctx->r[2] = 0;
}

void __sceSasSetVoice(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    const uint32_t addr = ctx->r[6], size = ctx->r[7], loop = ctx->r[8];
    if (size == 0 || (size & 15u) != 0) { ctx->r[2] = kErrAdpcmSize; return; }
    if (loop > 1u) { ctx->r[2] = kErrLoopMode; return; }
    v->source = Source::Vag;
    v->addr = addr;
    v->length = size;
    v->loop_start = loop ? 0 : -1;
    v->rewind();
}

void __sceSasSetVoicePCM(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    const uint32_t addr = ctx->r[6], samples = ctx->r[7];
    const int32_t loop = static_cast<int32_t>(ctx->r[8]);
    if (samples == 0 || samples > 0x10000u) { ctx->r[2] = kErrPcmSize; return; }
    if (loop >= static_cast<int32_t>(samples)) { ctx->r[2] = kErrLoopMode; return; }
    v->source = Source::Pcm;
    v->addr = addr;
    v->length = samples;
    v->loop_start = std::max(loop, -1);
    v->rewind();
}

void __sceSasSetVoiceATRAC3(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    const uint32_t context = ctx->r[6];
    if (!mapped(ctx, context, atrac::kContextBytes)) { ctx->r[2] = kErrAddress; return; }
    AtracInfo info;
    ctx->mem->read_block(context + atrac::kInfoOffset, &info, sizeof(info));
    // Only ATRAC3 with one channel can be a voice.
    auto codec = info.codec == atrac::kCodecAt3 && info.frame_bytes <= 0xC0u
                     ? AtracCodec::create(false, 1, info.frame_bytes, false) : nullptr;
    if (!codec) { ctx->r[2] = kErrState; return; }
    v->source = Source::Atrac3;
    v->atrac = {};
    v->atrac.context = context;
    v->atrac.codec = std::move(codec);
    v->rewind();
}

void __sceSasConcatenateATRAC3(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    if (v->source != Source::Atrac3) { ctx->r[2] = kErrState; return; }
    const uint32_t second = v->atrac.context + AtracStream::field(offsetof(AtracInfo, second_buffer));
    if (ctx->mem->read_u32(second) != AtracStream::kNoBuffer) { ctx->r[2] = kErrAtracQueueFull; return; }
    ctx->mem->write_u32(second, ctx->r[6]);
    ctx->mem->write_u32(v->atrac.context + AtracStream::field(offsetof(AtracInfo, second_buffer_bytes)), ctx->r[7]);
}

void __sceSasUnsetATRAC3(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    if (v->source == Source::Atrac3) v->source = Source::None;
    v->atrac = {};
}

void set_wave(CpuContext* ctx, Source source, uint32_t max_parameter, uint32_t error) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    if (ctx->r[6] > max_parameter) { ctx->r[2] = error; return; }
    v->source = source;
    v->parameter = static_cast<int32_t>(ctx->r[6]);
    v->rewind();
}
void __sceSasSetNoise(CpuContext* ctx) { set_wave(ctx, Source::Noise, 0x3Fu, kErrNoiseClock); }
void __sceSasSetTrianglarWave(CpuContext* ctx) { set_wave(ctx, Source::Triangle, 100u, kErrState); }
void __sceSasSetSteepWave(CpuContext* ctx) { set_wave(ctx, Source::Steep, 100u, kErrState); }

void __sceSasSetKeyOn(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    if (v->paused || v->on) { ctx->r[2] = kErrState; return; }
    v->rewind();
    v->on = v->playing = true;
    v->delay = kKeyOnDelay;
    v->envelope.height = 0;
    v->envelope.phase = Phase::Attack;
}

void __sceSasSetKeyOff(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    if (v->paused || !v->on) { ctx->r[2] = kErrState; return; }
    v->on = false;
    v->envelope.phase = Phase::Release;
}

void __sceSasSetPitch(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    if (ctx->r[6] > 0x4000u) { ctx->r[2] = kErrPitch; return; }
    v->pitch = static_cast<int32_t>(ctx->r[6]);
}

void __sceSasSetVolume(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    std::array<int32_t, 4> volume{};
    for (size_t i = 0; i < 4; ++i) { // arguments 3-6: $a2, $a3, $t0, $t1
        volume[i] = static_cast<int32_t>(ctx->r[6 + i]);
        if (volume[i] < -kVolumeMax || volume[i] > kVolumeMax) { ctx->r[2] = kErrVolume; return; }
    }
    v->left = volume[0];
    v->right = volume[1];
    v->send_left = volume[2];
    v->send_right = volume[3];
}

/// Programs can read the envelope settings of a voice in their SasCore.
void show_envelope(CpuContext* ctx, const Envelope& envelope) {
    const uint32_t voice = ctx->r[4] + kVoiceOffset + ctx->r[5] * kVoiceBytes;
    if (!mapped(ctx, voice, kVoiceBytes)) return;
    for (uint32_t i = 0; i < 4u; ++i) {
        ctx->mem->write_u32(voice + 0x18u + i * 4u, static_cast<uint32_t>(envelope.rate[i]));
        ctx->mem->write_u8(voice + 0x2Cu + i, static_cast<uint8_t>(envelope.curve[i]));
    }
    ctx->mem->write_u32(voice + 0x28u, static_cast<uint32_t>(envelope.sustain_level));
}

/// The attack only knows curves that rise, the decay and the release only ones that fall.
bool curve_allowed(size_t stage, uint32_t curve) {
    // The PSP only looks at the low bits of negative numbers.
    if (static_cast<int32_t>(curve) > kDirect) return false;
    const uint32_t allowed = stage == 0u ? 0x15u : stage == 2u ? 0x3Fu : 0x2Au;
    return (allowed >> (curve & 31u) & 1u) != 0u;
}

void __sceSasSetADSR(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    const uint32_t mask = ctx->r[6];
    for (size_t i = 0; i < 4; ++i) {
        if ((mask >> i & 1u) && static_cast<int32_t>(ctx->r[7 + i]) < 0) { ctx->r[2] = kErrAdsrValue; return; }
    }
    for (size_t i = 0; i < 4; ++i) {
        if (mask >> i & 1u) v->envelope.rate[i] = static_cast<int32_t>(ctx->r[7 + i]);
    }
    show_envelope(ctx, v->envelope);
}

void __sceSasSetADSRmode(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    const uint32_t mask = ctx->r[6];
    for (size_t i = 0; i < 4; ++i) {
        if ((mask >> i & 1u) && !curve_allowed(i, ctx->r[7 + i])) { ctx->r[2] = kErrAdsrMode; return; }
    }
    for (size_t i = 0; i < 4; ++i) {
        if (mask >> i & 1u) v->envelope.curve[i] = static_cast<int32_t>(ctx->r[7 + i] & 0xFFu);
    }
    show_envelope(ctx, v->envelope);
}

void __sceSasSetSL(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    v->envelope.sustain_level = static_cast<int32_t>(ctx->r[6]);
    show_envelope(ctx, v->envelope);
}

// The two packed words use the PlayStation SPU envelope layout.
void __sceSasSetSimpleADSR(CpuContext* ctx) {
    SasVoice* v = find_voice(ctx);
    if (!v) return;
    const uint32_t env1 = ctx->r[6] & 0xffffu, env2 = ctx->r[7] & 0xffffu;
    const auto table_rate = [](uint32_t n, uint32_t scale) -> int32_t {
        n &= 0x7Fu;
        if (n == 0x7Fu) return 0;
        return std::max(1, static_cast<int32_t>(((7u - (n & 3u)) << scale) >> (n >> 2)));
    };
    const uint32_t sustain_kind = env2 >> 13;
    if (sustain_kind & 1u) { ctx->r[2] = kErrAdsrMode; return; }
    static constexpr int32_t kSustainCurve[4] = {kLinearIncrease, kLinearDecrease, kLinearBent, kExponentDecrease};
    auto& e = v->envelope;
    const uint32_t decay = (env1 >> 4) & 15u, release = env2 & 31u;
    e.curve = {(env1 & 0x8000u) ? kLinearBent : kLinearIncrease, kExponentDecrease, kSustainCurve[sustain_kind >> 1],
               (env2 & 0x20u) ? kExponentDecrease : kLinearDecrease};
    e.rate[0] = table_rate(env1 >> 8, 26);
    e.rate[1] = decay == 0 ? 0x7fffffff : static_cast<int32_t>(0x80000000u >> decay);
    e.rate[2] = table_rate(env2 >> 6, e.curve[2] == kExponentDecrease ? 24u : 26u);
    if (release == 31u) e.rate[3] = 0;
    else if (env2 & 0x20u) e.rate[3] = release == 0 ? 0x7fffffff : static_cast<int32_t>(0x80000000u >> release);
    else e.rate[3] = release == 30u ? 0x40000000 : release == 29u ? 1 : static_cast<int32_t>(0x10000000u >> release);
    e.sustain_level = static_cast<int64_t>((env1 & 15u) + 1u) << 26;
    show_envelope(ctx, e);
}

void __sceSasSetPause(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    for (size_t i = 0; i < sas->voices.size(); ++i) {
        if (ctx->r[5] >> i & 1u) sas->voices[i].paused = ctx->r[6] != 0;
    }
}

void __sceSasGetPauseFlag(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    uint32_t flags = 0;
    for (size_t i = 0; i < sas->voices.size(); ++i) flags |= sas->voices[i].paused ? 1u << i : 0u;
    ctx->r[2] = flags;
}

void __sceSasGetEndFlag(CpuContext* ctx) {
    if (const SasState* sas = find_core(ctx)) ctx->r[2] = sas->end_flags;
}

void __sceSasGetEnvelopeHeight(CpuContext* ctx) {
    if (const SasVoice* v = find_voice(ctx)) ctx->r[2] = static_cast<uint32_t>(v->envelope.height);
}

void __sceSasGetAllEnvelopeHeights(CpuContext* ctx) {
    const SasState* sas = find_core(ctx);
    if (!sas) return;
    if (!mapped(ctx, ctx->r[5], sas->voices.size() * 4u)) { ctx->r[2] = kErrAddress; return; }
    for (size_t i = 0; i < sas->voices.size(); ++i) {
        ctx->mem->write_u32(ctx->r[5] + static_cast<uint32_t>(i) * 4u, static_cast<uint32_t>(sas->voices[i].envelope.height));
    }
}

void __sceSasGetGrain(CpuContext* ctx) {
    if (const SasState* sas = find_core(ctx)) ctx->r[2] = sas->grain;
}
void __sceSasSetGrain(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    if (!valid_grain(ctx->r[5])) { ctx->r[2] = 0x80420001u; return; }
    sas->grain = ctx->r[5];
}
void __sceSasGetOutputmode(CpuContext* ctx) {
    if (const SasState* sas = find_core(ctx)) ctx->r[2] = sas->output_mode;
}
void __sceSasSetOutputmode(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    if (ctx->r[5] > 1u) { ctx->r[2] = 0x80420003u; return; }
    sas->output_mode = ctx->r[5];
}

void __sceSasRevType(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    const int32_t type = static_cast<int32_t>(ctx->r[5]);
    if (type < -1 || type > 8) { ctx->r[2] = kErrFxType; return; }
    sas->effect_type = type;
    sas->reverb.set_type(type);
}
void __sceSasRevParam(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    if (ctx->r[5] > 127u) { ctx->r[2] = kErrFxDelay; return; }
    if (ctx->r[6] > 127u) { ctx->r[2] = kErrFxFeedback; return; }
    sas->effect_delay = static_cast<int32_t>(ctx->r[5]);
    sas->effect_feedback = static_cast<int32_t>(ctx->r[6]);
    sas->reverb.set_parameters(sas->effect_delay, sas->effect_feedback);
}
void __sceSasRevEVOL(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    if (ctx->r[5] > static_cast<uint32_t>(kVolumeMax) || ctx->r[6] > static_cast<uint32_t>(kVolumeMax)) {
        ctx->r[2] = kErrFxVolume;
        return;
    }
    sas->effect_left = static_cast<int32_t>(ctx->r[5]);
    sas->effect_right = static_cast<int32_t>(ctx->r[6]);
}
void __sceSasRevVON(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    sas->dry = ctx->r[5] != 0;
    sas->wet = ctx->r[6] != 0;
}

/// Mixes one grain. `keep` holds the volumes for the samples already in the
/// output buffer (__sceSasCoreWithMix), or is null to overwrite it.
void mix_grain(CpuContext* ctx, SasState& sas, const int32_t* keep) {
    const uint32_t out = ctx->r[5];
    const uint32_t channels = sas.output_mode == 0u ? 2u : 4u;
    const size_t bytes = static_cast<size_t>(sas.grain) * channels * 2u;
    if (!mapped(ctx, out, bytes)) { ctx->r[2] = kErrAddress; return; }
    std::vector<std::array<int32_t, 4>> mix(sas.grain); // dry L/R, send L/R
    sas.end_flags = 0;
    for (size_t i = 0; i < sas.voices.size(); ++i) {
        SasVoice& v = sas.voices[i];
        if (i < sas.max_voices && v.playing && !v.paused) {
            for (auto& frame : mix) {
                if (v.delay != 0u) { --v.delay; continue; }
                const int32_t raw = v.next_output_sample(*ctx->mem, sas.sample_rate);
                const int32_t level = static_cast<int32_t>(v.envelope.height >> 15); // 0..0x8000
                const int32_t s = static_cast<int32_t>((static_cast<int64_t>(raw) * level) >> 15);
                frame[0] += (s * v.left) >> 12;
                frame[1] += (s * v.right) >> 12;
                frame[2] += (s * v.send_left) >> 12;
                frame[3] += (s * v.send_right) >> 12;
                v.envelope.step();
                if (v.drained) v.envelope.phase = Phase::Off;
                if (v.envelope.phase == Phase::Off) {
                    v.envelope.height = 0;
                    v.playing = v.on = false;
                    break;
                }
            }
        }
        if (!v.playing) sas.end_flags |= 1u << i;
    }
    if (channels == 2u && sas.effect_type >= 0) {
        // The samples in between stay empty, as on the PSP.
        for (auto& frame : mix) {
            std::array<int32_t, 2> effect{};
            if (sas.reverb_turn) effect = sas.reverb.process(sas.wet ? frame[2] : 0, sas.wet ? frame[3] : 0);
            sas.reverb_turn = !sas.reverb_turn;
            frame[2] = effect[0];
            frame[3] = effect[1];
        }
    }
    std::vector<int16_t> samples(static_cast<size_t>(sas.grain) * channels);
    if (keep) ctx->mem->read_block(out, samples.data(), bytes);
    for (size_t i = 0; i < mix.size(); ++i) {
        for (uint32_t c = 0; c < channels; ++c) {
            // Stereo output is interleaved; the four-channel mode is planar.
            const size_t at = channels == 2u ? i * 2u + c : static_cast<size_t>(c) * sas.grain + i;
            int32_t value = mix[i][c];
            if (channels == 2u) {
                if (!sas.dry) value = 0;
                // With no effect chosen, this adds the sound unchanged.
                if (sas.wet)
                    value += (mix[i][c + 2u] * (c == 0u ? sas.effect_left : sas.effect_right)) >> 12;
            }
            if (keep) value += (samples[at] * keep[c & 1u]) >> 12;
            samples[at] = static_cast<int16_t>(std::clamp(value, -32768, 32767));
        }
    }
    ctx->mem->write_block(out, samples.data(), bytes);
    // The Media Engine mixes while other threads run.
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, kMixMicroseconds + sas.grain / 4u);
    ctx->r[2] = 0u;
}

void __sceSasCore(CpuContext* ctx) {
    if (SasState* sas = find_core(ctx)) mix_grain(ctx, *sas, nullptr);
}
void __sceSasCoreWithMix(CpuContext* ctx) {
    SasState* sas = find_core(ctx);
    if (!sas) return;
    if (sas->output_mode != 0u) { ctx->r[2] = kErrMixMode; return; }
    const int32_t keep[2] = {static_cast<int32_t>(ctx->r[6]), static_cast<int32_t>(ctx->r[7])};
    mix_grain(ctx, *sas, keep);
}

} // namespace

void register_sce_sas(nid::NidRegistry& reg) {
    reg.register_by_name("sceSasCore", "__sceSasInit", &__sceSasInit, true);
    reg.register_by_name("sceSasCore", "__sceSasSetVoice", &__sceSasSetVoice, true);
    reg.register_by_name("sceSasCore", "__sceSasSetVoicePCM", &__sceSasSetVoicePCM, true);
    reg.register_by_name("sceSasCore", "__sceSasSetVoiceATRAC3", &__sceSasSetVoiceATRAC3, true);
    reg.register_by_name("sceSasCore", "__sceSasConcatenateATRAC3", &__sceSasConcatenateATRAC3, true);
    reg.register_by_name("sceSasCore", "__sceSasUnsetATRAC3", &__sceSasUnsetATRAC3, true);
    reg.register_by_name("sceSasCore", "__sceSasSetNoise", &__sceSasSetNoise, true);
    reg.register_by_name("sceSasCore", "__sceSasSetTrianglarWave", &__sceSasSetTrianglarWave, true);
    reg.register_by_name("sceSasCore", "__sceSasSetSteepWave", &__sceSasSetSteepWave, true);
    reg.register_by_name("sceSasCore", "__sceSasSetKeyOn", &__sceSasSetKeyOn, true);
    reg.register_by_name("sceSasCore", "__sceSasSetKeyOff", &__sceSasSetKeyOff, true);
    reg.register_by_name("sceSasCore", "__sceSasSetPitch", &__sceSasSetPitch, true);
    reg.register_by_name("sceSasCore", "__sceSasSetVolume", &__sceSasSetVolume, true);
    reg.register_by_name("sceSasCore", "__sceSasSetADSR", &__sceSasSetADSR, true);
    reg.register_by_name("sceSasCore", "__sceSasSetADSRmode", &__sceSasSetADSRmode, true);
    reg.register_by_name("sceSasCore", "__sceSasSetSL", &__sceSasSetSL, true);
    reg.register_by_name("sceSasCore", "__sceSasSetSimpleADSR", &__sceSasSetSimpleADSR, true);
    reg.register_by_name("sceSasCore", "__sceSasSetPause", &__sceSasSetPause, true);
    reg.register_by_name("sceSasCore", "__sceSasGetPauseFlag", &__sceSasGetPauseFlag, true);
    reg.register_by_name("sceSasCore", "__sceSasGetEndFlag", &__sceSasGetEndFlag, true);
    reg.register_by_name("sceSasCore", "__sceSasGetEnvelopeHeight", &__sceSasGetEnvelopeHeight, true);
    reg.register_by_name("sceSasCore", "__sceSasGetAllEnvelopeHeights", &__sceSasGetAllEnvelopeHeights, true);
    reg.register_by_name("sceSasCore", "__sceSasGetGrain", &__sceSasGetGrain, true);
    reg.register_by_name("sceSasCore", "__sceSasSetGrain", &__sceSasSetGrain, true);
    reg.register_by_name("sceSasCore", "__sceSasGetOutputmode", &__sceSasGetOutputmode, true);
    reg.register_by_name("sceSasCore", "__sceSasSetOutputmode", &__sceSasSetOutputmode, true);
    reg.register_by_name("sceSasCore", "__sceSasRevType", &__sceSasRevType, true);
    reg.register_by_name("sceSasCore", "__sceSasRevParam", &__sceSasRevParam, true);
    reg.register_by_name("sceSasCore", "__sceSasRevEVOL", &__sceSasRevEVOL, true);
    reg.register_by_name("sceSasCore", "__sceSasRevVON", &__sceSasRevVON, true);
    reg.register_by_name("sceSasCore", "__sceSasCore", &__sceSasCore, true);
    reg.register_by_name("sceSasCore", "__sceSasCoreWithMix", &__sceSasCoreWithMix, true);
}

} // namespace anypsp::prx
