#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace anypsp::prx {

inline constexpr int kAudioChannelCount = 8;

struct AudioChannelState {
    bool reserved = false;
    uint32_t sample_count = 0; // samples queued per output call
    uint32_t format = 0;       // 0 = stereo (PSP_AUDIO_FORMAT_STEREO), 0x10 = mono
    uint32_t rest_frames = 0;  // queued frames not yet played
};

struct AudioOutputState {
    bool output_enabled = false; // live host output requested via set_audio_output_enabled()
    bool device_active = false;  // a real waveOut device is open and consuming the ring
    uint32_t sample_rate = 44100;
    uint32_t ring_capacity_frames = 0;
    uint32_t queued_frames = 0; // stereo frames waiting in the ring buffer
    uint64_t frames_queued_total = 0;
    uint64_t frames_played_total = 0;
    std::array<AudioChannelState, kAudioChannelCount> channels{};
};

/// Optional observer invoked with the stereo interleaved int16 PCM actually queued
/// (after volume scaling). Intended for tests/debugging; may be empty.
using AudioPcmObserver = std::function<void(const int16_t* interleaved_stereo, size_t frames)>;

/// Snapshot of the sceAudio output engine.
AudioOutputState get_audio_state();

/// Request live host playback (Win32 waveOut). Disabled by default so headless runs and
/// unit tests never touch an OS audio device: samples are still queued and consumed in
/// real time by a virtual playback clock, and every API behaves normally. On non-Windows
/// hosts enabling output remains a safe no-op (virtual playback only). If waveOutOpen
/// fails, playback also falls back to the virtual clock.
void set_audio_output_enabled(bool enabled);
bool is_audio_output_enabled();

/// Install/clear the PCM observer (see AudioPcmObserver).
void set_audio_pcm_observer(AudioPcmObserver observer);
/// Set the emulated system volume (0..30) and mute state.
void set_audio_master_volume(uint32_t volume, bool muted);

/// Stop host playback, drop queued samples and release every reserved channel.
/// The host enable flag and PCM observer are kept.
void reset_audio_output();

} // namespace anypsp::prx
