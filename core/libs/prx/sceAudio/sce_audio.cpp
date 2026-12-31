// sceAudio, sceAudioRouting and sceVaudio: sound output, and a microphone that hears nothing.
#include "libs/prx/sceAudio/sce_audio.hpp"

#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAudio/audio_mixer.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrInvalidSize = 0x80260006u;
constexpr uint32_t kErrInvalidFrequency = 0x8026000Au;
constexpr uint32_t kErrBusy = 0x80260002u;
constexpr uint32_t kErrInvalidMode = 0x80000107u;
constexpr uint32_t kErrUnsupported = 0x80000001u;
constexpr uint32_t kErrRoutingMode = 0x802C01FEu;

AudioMixer& mixer() {
    static AudioMixer instance;
    return instance;
}

int32_t signed_arg(const CpuContext* ctx, int index) { return static_cast<int32_t>(ctx->r[4 + index]); }

/// Lets other threads run and keeps the result.
void finish_after(CpuContext* ctx, uint32_t result, uint64_t microseconds) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
    ctx->r[2] = result;
}

// ---- sceVaudio, which plays through the channel with a sampling rate ----

bool g_vaudio_reserved = false;
bool g_vaudio_effect = false; // reserved with sceVaudio_E8E78DC8

void sceVaudioChReserve(CpuContext* ctx) {
    const uint32_t samples = ctx->r[4], rate = ctx->r[5], channels = ctx->r[6];
    if (samples != 256u && samples != 576u && samples != 1024u && samples != 1152u && samples != 2048u) {
        ctx->r[2] = 0x80000104u;
        return;
    }
    if (channels != 2u) { ctx->r[2] = 0x80000108u; return; }
    // This stays set when the channel is not free: only a release that works clears it.
    if (std::exchange(g_vaudio_reserved, true)) { ctx->r[2] = 0x80000021u; return; }
    finish_after(ctx, mixer().stream_reserve(samples, rate, channels), 200);
}
void sceVaudioChRelease(CpuContext* ctx) {
    mixer().stream_drain(ctx);
    ctx->r[2] = mixer().stream_release();
    if (ctx->r[2] == 0u) g_vaudio_reserved = g_vaudio_effect = false;
}
/// Reserves the channel with an effect of the Media Engine, for the menu's video player. Which one is not known, so
/// the sound stays as it is.
void sceVaudio_E8E78DC8(CpuContext* ctx) {
    sceVaudioChReserve(ctx);
    if (ctx->r[2] == 0u) g_vaudio_effect = true;
}
/// Changes that effect's strength.
void sceVaudio_504E4745(CpuContext* ctx) {
    if (!g_vaudio_effect) ctx->r[2] = kErrUnsupported;
    else ctx->r[2] = ctx->r[4] < 0x400u || ctx->r[4] > 0x1000u ? 0x800001FEu : 0u;
}
void sceVaudioOutputBlocking(CpuContext* ctx) {
    ctx->r[2] = mixer().stream_output(ctx, signed_arg(ctx, 0), ctx->r[5]);
}
void sceVaudioSetEffectType(CpuContext* ctx) {
    if (ctx->r[4] >= 5) ctx->r[2] = kErrInvalidMode;
    else if (ctx->r[4] != 0) ctx->r[2] = kErrUnsupported; // ME effects are not emulated.
    else ctx->r[2] = 0;
}
void sceVaudioSetAlcMode(CpuContext* ctx) {
    if (ctx->r[4] >= 2) ctx->r[2] = kErrInvalidMode;
    else if (ctx->r[4] != 0) ctx->r[2] = kErrUnsupported; // ME normalization is not emulated.
    else ctx->r[2] = 0;
}

// ---- the eight channels ----

void sceAudioChReserve(CpuContext* ctx) {
    ctx->r[2] = mixer().reserve(signed_arg(ctx, 0), signed_arg(ctx, 1), signed_arg(ctx, 2));
}
void sceAudioChRelease(CpuContext* ctx) { ctx->r[2] = mixer().release(signed_arg(ctx, 0)); }
void sceAudioOutput(CpuContext* ctx) {
    const int32_t volume = signed_arg(ctx, 1);
    ctx->r[2] = mixer().output(ctx, signed_arg(ctx, 0), volume, volume, ctx->r[6], false);
}
void sceAudioOutputBlocking(CpuContext* ctx) {
    const int32_t volume = signed_arg(ctx, 1);
    ctx->r[2] = mixer().output(ctx, signed_arg(ctx, 0), volume, volume, ctx->r[6], true);
}
void sceAudioOutputPanned(CpuContext* ctx) {
    ctx->r[2] = mixer().output(ctx, signed_arg(ctx, 0), signed_arg(ctx, 1), signed_arg(ctx, 2), ctx->r[7], false);
}
void sceAudioOutputPannedBlocking(CpuContext* ctx) {
    // Unlike the others, this one takes no negative volumes.
    if (signed_arg(ctx, 1) < 0 || signed_arg(ctx, 2) < 0) { ctx->r[2] = 0x8026000Bu; return; }
    ctx->r[2] = mixer().output(ctx, signed_arg(ctx, 0), signed_arg(ctx, 1), signed_arg(ctx, 2), ctx->r[7], true);
}
void sceAudioOneshotOutput(CpuContext* ctx) {
    ctx->r[2] = mixer().output_once(ctx, signed_arg(ctx, 0), signed_arg(ctx, 1), signed_arg(ctx, 2),
                                    signed_arg(ctx, 3), signed_arg(ctx, 4), ctx->r[9]);
}
void sceAudioChangeChannelVolume(CpuContext* ctx) {
    ctx->r[2] = mixer().set_volume(signed_arg(ctx, 0), signed_arg(ctx, 1), signed_arg(ctx, 2));
}
void sceAudioChangeChannelConfig(CpuContext* ctx) {
    ctx->r[2] = mixer().set_format(signed_arg(ctx, 0), signed_arg(ctx, 1));
}
void sceAudioGetChannelRestLen(CpuContext* ctx) { ctx->r[2] = mixer().rest(signed_arg(ctx, 0), false); }
void sceAudioGetChannelRestLength(CpuContext* ctx) { ctx->r[2] = mixer().rest(signed_arg(ctx, 0), true); }
void sceAudioSetChannelDataLen(CpuContext* ctx) {
    ctx->r[2] = mixer().set_length(signed_arg(ctx, 0), signed_arg(ctx, 1));
}

// ---- the channel with a sampling rate ----

void sceAudioSRCChReserve(CpuContext* ctx) {
    ctx->r[2] = mixer().stream_reserve(ctx->r[4], ctx->r[5], ctx->r[6]);
}
void sceAudioSRCChRelease(CpuContext* ctx) { ctx->r[2] = mixer().stream_release(); }
void sceAudioSRCOutputBlocking(CpuContext* ctx) {
    ctx->r[2] = mixer().stream_output(ctx, signed_arg(ctx, 0), ctx->r[5]);
}
void sceAudioOutput2Reserve(CpuContext* ctx) { ctx->r[2] = mixer().stream_reserve(ctx->r[4], 44100u, 2u); }
void sceAudioOutput2Release(CpuContext* ctx) { ctx->r[2] = mixer().stream_release(); }
void sceAudioOutput2ChangeLength(CpuContext* ctx) { ctx->r[2] = mixer().stream_set_length(signed_arg(ctx, 0)); }
void sceAudioOutput2OutputBlocking(CpuContext* ctx) {
    ctx->r[2] = mixer().stream_output(ctx, signed_arg(ctx, 0), ctx->r[5]);
}
void sceAudioOutput2GetRestSample(CpuContext* ctx) { ctx->r[2] = mixer().stream_rest(); }

// ---- the microphone: it records silence, in the time a real one takes ----

bool g_input_ready = false;
uint64_t g_input_end = 0; // when the recording is complete, on the host's clock
uint32_t g_input_samples = 0;

void record(CpuContext* ctx, bool blocking) {
    const int32_t samples = signed_arg(ctx, 0);
    const uint32_t rate = ctx->r[5], address = ctx->r[6];
    if (!g_input_ready) { ctx->r[2] = kErrUnsupported; return; }
    if (samples <= 0 || samples % 64 != 0) { ctx->r[2] = kErrInvalidSize; return; }
    if (rate != 44100u && rate != 22050u && rate != 11025u) { ctx->r[2] = kErrInvalidFrequency; return; }
    if (address == 0u) { ctx->r[2] = 0; return; }
    if (host_now_us() < g_input_end) { ctx->r[2] = kErrBusy; return; }
    const std::vector<int16_t> silence(static_cast<size_t>(samples));
    try {
        ctx->mem->write_block(address, silence.data(), silence.size() * sizeof(int16_t));
    } catch (const std::exception&) {
        ctx->r[2] = 0x800200D3u;
        return;
    }
    g_input_samples = static_cast<uint32_t>(samples);
    g_input_end = host_now_us() + uint64_t{g_input_samples} * 1'000'000u / rate;
    if (blocking) guest_wait_until(ctx, g_input_end);
    ctx->r[2] = g_input_samples;
}
void sceAudioInput(CpuContext* ctx) { record(ctx, false); }
void sceAudioInputBlocking(CpuContext* ctx) { record(ctx, true); }
void sceAudioInputInit(CpuContext* ctx) {
    g_input_ready = true;
    finish_after(ctx, 0, 1000);
}
void sceAudioInputInitEx(CpuContext* ctx) { sceAudioInputInit(ctx); }
void sceAudioPollInputEnd(CpuContext* ctx) { ctx->r[2] = host_now_us() < g_input_end ? 1u : 0u; }
void sceAudioWaitInputEnd(CpuContext* ctx) {
    guest_wait_until(ctx, g_input_end);
    ctx->r[2] = 0;
}
void sceAudioGetInputLength(CpuContext* ctx) {
    ctx->r[2] = g_input_samples;
}

// ---- the microphone of the camera and headset that connect over USB, which records silence too ----
// Behaviour as in PPSSPP's sceUsbMic: no recording of a PSP is known.

struct UsbRecording {
    uint64_t start = 0, end = 0; // on the host's clock
    uint32_t samples = 0, rate = 44100;
};
UsbRecording g_usb_recording;

void record_usb(CpuContext* ctx, bool blocking) {
    constexpr uint32_t kBadSamples = 0x80243806u, kBadRate = 0x8024380Au, kMostSamples = 0x100000u;
    const uint32_t samples = ctx->r[4], rate = ctx->r[5];
    if (samples == 0 || samples > kMostSamples || samples % 64 != 0) { ctx->r[2] = kBadSamples; return; }
    if (rate != 44100u && rate != 22050u && rate != 11025u) { ctx->r[2] = kBadRate; return; }
    const std::vector<int16_t> silence(samples);
    try {
        ctx->mem->write_block(ctx->r[6], silence.data(), silence.size() * sizeof(int16_t));
    } catch (const std::exception&) {
        ctx->r[2] = 0xFFFFFFFFu;
        return;
    }
    const uint64_t now = host_now_us();
    g_usb_recording = {now, now + uint64_t{samples} * 1'000'000u / rate, samples, rate};
    if (blocking) guest_wait_until(ctx, g_usb_recording.end);
    ctx->r[2] = samples;
}
void sceUsbMicInput(CpuContext* ctx) { record_usb(ctx, false); }
void sceUsbMicInputBlocking(CpuContext* ctx) { record_usb(ctx, true); }
void sceUsbMicInputInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbMicInputInitEx(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbMicPollInputEnd(CpuContext* ctx) { ctx->r[2] = host_now_us() < g_usb_recording.end ? 1u : 0u; }
void sceUsbMicWaitInputEnd(CpuContext* ctx) {
    // Other threads get their turn even when nothing is being recorded.
    constexpr uint64_t kShortWait = 100;
    if (host_now_us() >= g_usb_recording.end) { finish_after(ctx, 0, kShortWait); return; }
    guest_wait_until(ctx, g_usb_recording.end);
    ctx->r[2] = 0;
}
/// The samples recorded so far.
void sceUsbMicGetInputLength(CpuContext* ctx) {
    const uint64_t done = (host_now_us() - g_usb_recording.start) * g_usb_recording.rate / 1'000'000u;
    ctx->r[2] = static_cast<uint32_t>(std::min<uint64_t>(done, g_usb_recording.samples));
}

// ---- the rest ----

void sceAudioInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioEnd(CpuContext* ctx) {
    reset_audio_output();
    ctx->r[2] = 0;
}
void sceAudioSRCInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioLoopbackTest(CpuContext* ctx) { ctx->r[2] = 0; }

uint32_t g_routing_mode = 0, g_routing_volume_mode = 0;

void sceAudioRoutingGetMode(CpuContext* ctx) { ctx->r[2] = g_routing_mode; }
void sceAudioRoutingSetMode(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] < 4u ? std::exchange(g_routing_mode, ctx->r[4]) : kErrRoutingMode;
}
void sceAudioRoutingGetVolumeMode(CpuContext* ctx) { ctx->r[2] = g_routing_volume_mode; }
void sceAudioRoutingSetVolumeMode(CpuContext* ctx) {
    if (ctx->r[4] >= 2u) { ctx->r[2] = kErrRoutingMode; return; }
    g_routing_volume_mode = ctx->r[4];
    ctx->r[2] = 0; // not the earlier mode, unlike the other one
}
void sceAudioSetFrequency(CpuContext* ctx) {
    if (ctx->r[4] != 44100u && ctx->r[4] != 48000u) { ctx->r[2] = kErrInvalidFrequency; return; }
    mixer().set_sample_rate(ctx->r[4]);
    ctx->r[2] = 0;
}
int32_t g_volume_offset = 0;
void sceAudioSetVolumeOffset(CpuContext* ctx) {
    g_volume_offset = signed_arg(ctx, 0);
    ctx->r[2] = 0;
}

} // namespace

AudioOutputState get_audio_state() { return mixer().state(); }
void set_audio_output_enabled(bool enabled) { mixer().set_enabled(enabled); }
bool is_audio_output_enabled() { return mixer().enabled(); }
void set_audio_pcm_observer(AudioPcmObserver observer) { mixer().set_observer(std::move(observer)); }
void set_audio_master_volume(uint32_t volume, bool muted) {
    mixer().set_master_volume(muted ? 0u : std::min(volume, 30u));
}
void reset_audio_output() {
    mixer().reset();
    g_vaudio_reserved = g_vaudio_effect = g_input_ready = false;
    g_input_end = 0;
    g_input_samples = 0;
    g_usb_recording = {};
    g_routing_mode = g_routing_volume_mode = 0;
}

// Run after the generic driver catalogs so both import libraries reach the same channel.
void register_sce_virtual_audio(nid::NidRegistry& reg) {
    for (const char* lib : {"sceAudio", "sceAudio_driver"}) {
        reg.register_by_name(lib, "sceAudioSRCChReserve", &sceAudioSRCChReserve, true);
        reg.register_by_name(lib, "sceAudioSRCChRelease", &sceAudioSRCChRelease, true);
        reg.register_by_name(lib, "sceAudioSRCOutputBlocking", &sceAudioSRCOutputBlocking, true);
        reg.register_by_name(lib, "sceAudioOutput2Reserve", &sceAudioOutput2Reserve, true);
        reg.register_by_name(lib, "sceAudioOutput2Release", &sceAudioOutput2Release, true);
        reg.register_by_name(lib, "sceAudioOutput2ChangeLength", &sceAudioOutput2ChangeLength, true);
        reg.register_by_name(lib, "sceAudioOutput2OutputBlocking", &sceAudioOutput2OutputBlocking, true);
        reg.register_by_name(lib, "sceAudioOutput2GetRestSample", &sceAudioOutput2GetRestSample, true);
    }
    reg.register_handler("sceVaudio", 0xE8E78DC8u, "sceVaudio_E8E78DC8", &sceVaudio_E8E78DC8, true);
    reg.register_handler("sceVaudio", 0x504E4745u, "sceVaudio_504E4745", &sceVaudio_504E4745, true);
    for (const char* lib : {"sceVaudio", "sceVaudio_driver"}) {
        reg.register_by_name(lib, "sceVaudioChReserve", &sceVaudioChReserve, true);
        reg.register_by_name(lib, "sceVaudioChReserveBuffering", &sceVaudioChReserve, true);
        reg.register_by_name(lib, "sceVaudioChRelease", &sceVaudioChRelease, true);
        reg.register_by_name(lib, "sceVaudioOutputBlocking", &sceVaudioOutputBlocking, true);
        reg.register_by_name(lib, "sceVaudioSetEffectType", &sceVaudioSetEffectType, true);
        reg.register_by_name(lib, "sceVaudioSetAlcMode", &sceVaudioSetAlcMode, true);
    }

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceAudio_driver", 0x250F4101u, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);
    reg.register_handler("sceAudio_driver", 0x4754D283u, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);
    reg.register_handler("sceAudio_driver", 0x9FC0FD4Fu, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);
    reg.register_handler("sceAudio_driver", 0xA500F7F2u, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);
    reg.register_handler("sceAudio_driver", 0xB90DB3A0u, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);
    reg.register_handler("sceAudio_driver", 0xDF6CBA44u, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);
    reg.register_handler("sceAudio_driver", 0xF4F443A2u, "sceAudioOutput2GetRestSample",
                         &sceAudioOutput2GetRestSample, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceAudio_driver", "sceAudioChRelease", &sceAudioChRelease,
                          {0x24AD0624u, 0x31DB12BCu, 0x32228C37u, 0x3E3C44F1u, 0xA05BAA21u,
                           0xA6FD1A21u, 0xB70C9449u, 0xC2031226u});
    reg.register_variants("sceAudio_driver", "sceAudioChReserve", &sceAudioChReserve,
                          {0x10E94C2Eu, 0x16B6C3ACu, 0x64B9E089u, 0x6985717Bu, 0xBD758B3Bu,
                           0xC08F9F54u, 0xE4A9D621u, 0xF84226FBu});
    reg.register_variants("sceAudio_driver", "sceAudioChangeChannelConfig",
                          &sceAudioChangeChannelConfig,
                          {0x027E9E8Bu, 0x5A0397C5u, 0x7404CF0Eu, 0x8B78CE95u, 0xB6E3C6DBu,
                           0xCD62C216u, 0xDA692AA3u, 0xE73CE6EEu});
    reg.register_variants("sceAudio_driver", "sceAudioChangeChannelVolume",
                          &sceAudioChangeChannelVolume,
                          {0x20856A07u, 0x57AB835Du, 0xA25A3346u, 0xB99D064Fu, 0xDA9B8B7Au,
                           0xDEF3E3AFu, 0xF0A71012u, 0xF9504CA4u});
    reg.register_variants("sceAudio_driver", "sceAudioEnd", &sceAudioEnd,
                          {0x2175E3D7u, 0x2DF5B339u, 0x3C20F1F3u, 0x6BA2DA38u, 0x6F45A811u,
                           0xD5CE71B8u, 0xFADC7CBBu, 0xFC7AA255u});
    reg.register_variants("sceAudio_driver", "sceAudioGetChannelRestLen",
                          &sceAudioGetChannelRestLen,
                          {0x415C02D3u, 0x47A07980u, 0x52F5804Eu, 0x79AF2DA3u, 0x8D8D8D28u,
                           0xAD7A0669u, 0xC7D0C9AAu, 0xD81BCF3Fu});
    reg.register_variants("sceAudio_driver", "sceAudioGetChannelRestLength",
                          &sceAudioGetChannelRestLength,
                          {0x322078A5u, 0x77EBE4A2u, 0x80BCF50Cu, 0x8809D0CDu, 0xA388ABDBu,
                           0xB282F4B2u, 0xE39449B6u, 0xFCC526B7u});
    reg.register_variants("sceAudio_driver", "sceAudioOutput", &sceAudioOutput,
                          {0x035C14C6u, 0x0A4450DBu, 0x2047EAD8u, 0x324BA73Du, 0x960A4530u,
                           0xA5C0603Bu, 0xD35EFCD9u, 0xF7083625u});
    reg.register_variants("sceAudio_driver", "sceAudioOutputBlocking", &sceAudioOutputBlocking,
                          {0x2FD643D0u, 0x61BBE62Du, 0x798FB2A3u, 0xA906D208u, 0xC66BDCA1u,
                           0xD3D66AB8u, 0xD42588C3u, 0xF355A263u});
    reg.register_variants("sceAudio_driver", "sceAudioOutputPanned", &sceAudioOutputPanned,
                          {0x04D5E360u, 0x47D06FE6u, 0x548EEFD1u, 0x850A552Bu, 0xBE6F1721u,
                           0xC847973Eu, 0xE8D4EE26u, 0xF66A2442u});
    reg.register_variants("sceAudio_driver", "sceAudioOutputPannedBlocking",
                          &sceAudioOutputPannedBlocking,
                          {0x0B61478Eu, 0x23F19798u, 0x5140D94Fu, 0xB29D727Fu, 0xBA830657u,
                           0xBF50BB5Bu, 0xC4839793u, 0xDC34AC20u});
    reg.register_variants("sceAudio_driver", "sceAudioSRCChRelease", &sceAudioSRCChRelease,
                          {0x0363F674u, 0x0399579Bu, 0x0CCCF5A6u, 0x138A70F1u, 0x3E3FAE75u,
                           0xC3C2C4B4u, 0xD4828217u, 0xF462A7B9u});
    reg.register_variants("sceAudio_driver", "sceAudioSRCChReserve", &sceAudioSRCChReserve,
                          {0x4036F0AEu, 0x669D93E4u, 0x7D47BCCEu, 0xA502088Eu, 0xBD58E6BCu,
                           0xBFC404F6u, 0xC15BE9A3u, 0xE9BCD519u});
    reg.register_variants("sceAudio_driver", "sceAudioSRCOutputBlocking",
                          &sceAudioSRCOutputBlocking,
                          {0x3DD1B4BEu, 0x43645E69u, 0x475F41FEu, 0x909092ABu, 0x94E28BDDu,
                           0xCD272A5Du, 0xE26E49E7u, 0xE525C8F9u});
    reg.register_variants("sceAudio_driver", "sceAudioSetChannelDataLen",
                          &sceAudioSetChannelDataLen,
                          {0x3F4D81C1u, 0x52E455A3u, 0x6F968893u, 0x8C5C6807u, 0x9DF11DD1u,
                           0xA17F55D7u, 0xB212064Du, 0xC9DEA954u});
    reg.register_variants("sceAudio_driver", "sceAudioSetFrequency", &sceAudioSetFrequency,
                          {0x0BF0FA03u, 0x3BC80CF6u, 0x442588EBu, 0x45543440u, 0x8E86E0CFu,
                           0x9A34BC0Du, 0x9DB844C6u, 0xD1B9083Au});
    reg.register_variants("sceAudio_driver", "sceAudioSetVolumeOffset", &sceAudioSetVolumeOffset,
                          {0x096DDD84u, 0x31D13EBDu, 0x56F2651Bu, 0xA8B12BF0u, 0xBF1E8C42u,
                           0xDDB4EFE9u, 0xE13F276Du, 0xED4A5679u});
    reg.register_variants("sceVshBridge", "vshAudioSRCChRelease", &sceAudioSRCChRelease,
                          {0x00CDA834u, 0x14391905u, 0x81FD3FF4u, 0xB64DD31Au, 0xC58D0939u,
                           0xCBBE4FA1u, 0xD992362Du, 0xE3E6CBFCu, 0xE4A91AF2u, 0xE7BC09FAu});
    reg.register_variants("sceVshBridge", "vshAudioSRCChReserve", &sceAudioSRCChReserve,
                          {0x186D1277u, 0x2C7C1E8Du, 0x31C6E1E8u, 0x538FAEACu, 0x8EF3A0DAu,
                           0x9064678Du, 0xB23D3DC3u, 0xB7F233A2u, 0xD616FF24u, 0xF56EB180u});
    reg.register_variants("sceVshBridge", "vshAudioSRCOutputBlocking", &sceAudioSRCOutputBlocking,
                          {0x0E7B8C78u, 0x3B3D9F5Du, 0x3EEDD5D7u, 0x4CA1F6DAu, 0x5A12F9B2u,
                           0x6CF81E5Fu, 0xAE9C10A8u, 0xC5B25CA7u, 0xD74C5475u, 0xEDF34E44u});
    reg.register_variants("sceVshBridge", "vshAudioSetFrequency", &sceAudioSetFrequency,
                          {0x33F0DF59u, 0x43DE7D12u, 0x441C6CF8u, 0x465F3622u, 0x4FDB0095u,
                           0x687D715Du, 0x7B67394Eu, 0xABDF01CCu, 0xBC5F71D5u, 0xC8365003u});
    reg.register_variants("sceVshBridge", "vshVaudioChRelease", &sceVaudioChRelease,
                          {0x01789C5Bu, 0x07EC5661u, 0x141C2FCDu, 0x1995DC5Cu, 0x5FB9E950u,
                           0x7816D515u, 0x7D8D66A2u, 0x82314DEEu, 0xB56B0B9Au, 0xD6C04269u});
    reg.register_variants("sceVshBridge", "vshVaudioChReserve", &sceVaudioChReserve,
                          {0x0E87EC0Cu, 0x3DCD4D03u, 0x448B089Eu, 0x4D4CB4F3u, 0x56B460D9u,
                           0x8C440581u, 0x95B67365u, 0xAF135135u, 0xD01BB60Au, 0xD8FA3B2Fu});
    reg.register_variants("sceVshBridge", "vshVaudioOutputBlocking", &sceVaudioOutputBlocking,
                          {0x146058E1u, 0x274BB6AEu, 0x5F74D1BBu, 0x6CE80223u, 0x7946DF77u,
                           0x7F1EA198u, 0xA314D1A4u, 0xCC2994C8u, 0xE61AA670u, 0xEB7B7992u});
}

void register_sce_audio(nid::NidRegistry& reg) {
    reg.register_by_name("sceUsbMic", "sceUsbMicGetInputLength", &sceUsbMicGetInputLength, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInput", &sceUsbMicInput, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInputBlocking", &sceUsbMicInputBlocking, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInputInit", &sceUsbMicInputInit, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInputInitEx", &sceUsbMicInputInitEx, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicPollInputEnd", &sceUsbMicPollInputEnd, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicWaitInputEnd", &sceUsbMicWaitInputEnd, true);
    reg.register_by_name("sceAudio", "sceAudioChReserve", &sceAudioChReserve, true);
    reg.register_by_name("sceAudio", "sceAudioChRelease", &sceAudioChRelease, true);
    reg.register_by_name("sceAudio", "sceAudioOutputBlocking", &sceAudioOutputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioOutput", &sceAudioOutput, true);
    reg.register_by_name("sceAudio", "sceAudioOutputPanned", &sceAudioOutputPanned, true);
    reg.register_by_name("sceAudio", "sceAudioOutputPannedBlocking", &sceAudioOutputPannedBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioChangeChannelVolume", &sceAudioChangeChannelVolume, true);
    reg.register_by_name("sceAudio", "sceAudioChangeChannelConfig", &sceAudioChangeChannelConfig, true);
    reg.register_by_name("sceAudio", "sceAudioGetChannelRestLen", &sceAudioGetChannelRestLen, true);
    reg.register_by_name("sceAudio", "sceAudioGetChannelRestLength", &sceAudioGetChannelRestLength, true);
    reg.register_by_name("sceAudio", "sceAudioSetChannelDataLen", &sceAudioSetChannelDataLen, true);
    reg.register_by_name("sceAudio", "sceAudioSRCChReserve", &sceAudioSRCChReserve, true);
    reg.register_by_name("sceAudio", "sceAudioSRCChRelease", &sceAudioSRCChRelease, true);
    reg.register_by_name("sceAudio", "sceAudioSRCOutputBlocking", &sceAudioSRCOutputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioSRCInit", &sceAudioSRCInit, true);
    reg.register_by_name("sceAudio", "sceAudioSRCTerm", &sceAudioSRCTerm, true);
    reg.register_by_name("sceAudio", "sceAudioInputInit", &sceAudioInputInit, true);
    reg.register_by_name("sceAudio", "sceAudioInput", &sceAudioInput, true);
    reg.register_by_name("sceAudio", "sceAudioGetInputLength", &sceAudioGetInputLength, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2GetRestSample", &sceAudioOutput2GetRestSample, true);
    reg.register_by_name("sceAudio", "sceAudioInit", &sceAudioInit, true);
    reg.register_by_name("sceAudio", "sceAudioEnd", &sceAudioEnd, true);
    reg.register_by_name("sceAudio", "sceAudioInputBlocking", &sceAudioInputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioInputInitEx", &sceAudioInputInitEx, true);
    reg.register_by_name("sceAudio", "sceAudioLoopbackTest", &sceAudioLoopbackTest, true);
    reg.register_by_name("sceAudio", "sceAudioOneshotOutput", &sceAudioOneshotOutput, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2ChangeLength", &sceAudioOutput2ChangeLength, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2OutputBlocking", &sceAudioOutput2OutputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2Release", &sceAudioOutput2Release, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2Reserve", &sceAudioOutput2Reserve, true);
    reg.register_by_name("sceAudio", "sceAudioPollInputEnd", &sceAudioPollInputEnd, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingGetMode", &sceAudioRoutingGetMode, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingGetVolumeMode", &sceAudioRoutingGetVolumeMode, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingSetMode", &sceAudioRoutingSetMode, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingSetVolumeMode", &sceAudioRoutingSetVolumeMode, true);
    reg.register_by_name("sceAudio", "sceAudioSetFrequency", &sceAudioSetFrequency, true);
    reg.register_by_name("sceAudio", "sceAudioSetVolumeOffset", &sceAudioSetVolumeOffset, true);
    reg.register_by_name("sceAudio", "sceAudioWaitInputEnd", &sceAudioWaitInputEnd, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingGetMode", &sceAudioRoutingGetMode, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingGetVolumeMode", &sceAudioRoutingGetVolumeMode, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingSetMode", &sceAudioRoutingSetMode, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingSetVolumeMode", &sceAudioRoutingSetVolumeMode, true);
    // sceAudio_driver (28 named APIs wired directly to the sceAudio handlers)
    reg.register_by_name("sceAudio_driver", "sceAudioInputBlocking", &sceAudioInputBlocking, true);
    reg.register_by_name("sceAudio_driver", "sceAudioOutputBlocking", &sceAudioOutputBlocking, true);
    reg.register_by_name("sceAudio_driver", "sceAudioOutputPannedBlocking", &sceAudioOutputPannedBlocking, true);
    reg.register_by_name("sceAudio_driver", "sceAudioEnd", &sceAudioEnd, true);
    reg.register_by_name("sceAudio_driver", "sceAudioOneshotOutput", &sceAudioOneshotOutput, true);
    reg.register_by_name("sceAudio_driver", "sceAudioChReserve", &sceAudioChReserve, true);
    reg.register_by_name("sceAudio_driver", "sceAudioInput", &sceAudioInput, true);
    reg.register_by_name("sceAudio_driver", "sceAudioChRelease", &sceAudioChRelease, true);
    reg.register_by_name("sceAudio_driver", "sceAudioInputInit", &sceAudioInputInit, true);
    reg.register_by_name("sceAudio_driver", "sceAudioInit", &sceAudioInit, true);
    reg.register_by_name("sceAudio_driver", "sceAudioWaitInputEnd", &sceAudioWaitInputEnd, true);
    reg.register_by_name("sceAudio_driver", "sceAudioOutput", &sceAudioOutput, true);
    reg.register_by_name("sceAudio_driver", "sceAudioSetVolumeOffset", &sceAudioSetVolumeOffset, true);
    reg.register_by_name("sceAudio_driver", "sceAudioChangeChannelConfig", &sceAudioChangeChannelConfig, true);
    reg.register_by_name("sceAudio_driver", "sceAudioSetFrequency", &sceAudioSetFrequency, true);
    reg.register_by_name("sceAudio_driver", "sceAudioPollInputEnd", &sceAudioPollInputEnd, true);
    reg.register_by_name("sceAudio_driver", "sceAudioGetInputLength", &sceAudioGetInputLength, true);
    reg.register_by_name("sceAudio_driver", "sceAudioLoopbackTest", &sceAudioLoopbackTest, true);
    reg.register_by_name("sceAudio_driver", "sceAudioChangeChannelVolume", &sceAudioChangeChannelVolume, true);
    reg.register_by_name("sceAudio_driver", "sceAudioSetChannelDataLen", &sceAudioSetChannelDataLen, true);
    reg.register_by_name("sceAudio_driver", "sceAudioOutputPanned", &sceAudioOutputPanned, true);
    reg.register_by_name("sceAudio_driver", "sceAudioInputInitEx", &sceAudioInputInitEx, true);
    reg.register_by_name("sceAudio_driver", "sceAudioGetChannelRestLen", &sceAudioGetChannelRestLen, true);
    reg.register_by_name("sceAudio_driver", "sceAudioSRCChReserve", &sceAudioSRCChReserve, true);
    reg.register_by_name("sceAudio_driver", "sceAudioSRCChRelease", &sceAudioSRCChRelease, true);
    reg.register_by_name("sceAudio_driver", "sceAudioOutput2GetRestSample", &sceAudioOutput2GetRestSample, true);
    reg.register_by_name("sceAudio_driver", "sceAudioGetChannelRestLength", &sceAudioGetChannelRestLength, true);
    reg.register_by_name("sceAudio_driver", "sceAudioSRCOutputBlocking", &sceAudioSRCOutputBlocking, true);
}

} // namespace anypsp::prx
