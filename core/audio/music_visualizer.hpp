#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace anypsp::audio {

enum class VisualizerMode : uint8_t {
    WaveRibbon = 0,
    SpectrumBars = 1,
    Oscilloscope = 2,
};

/// Real-time clean-room FFT & waveform analyzer for the AnyPSP music system and VSH visualizer.
/// Designed to attach directly to sceAudio's AudioPcmObserver callback.
class AudioVisualizer {
public:
    static constexpr size_t kFftSize = 256;
    static constexpr size_t kDefaultBands = 16;

    AudioVisualizer();

    /// Feeds interleaved stereo signed 16-bit PCM frames into the ring buffer.
    void push_pcm_stereo_i16(const int16_t* samples, size_t frames);

    /// Runs the Hann-windowed radix-2 FFT and updates energy/spectrum/waveform snapshots.
    void analyze();

    /// Resets all buffers and smoothed band states to silence.
    void reset();

    /// Returns the most recent normalized mono waveform (kFftSize samples in [-1, 1]).
    std::array<float, kFftSize> waveform() const;

    /// Returns log-spaced magnitude spectrum bars in [0, 1] with smooth decay.
    std::vector<float> spectrum_bands(size_t band_count = kDefaultBands) const;

    /// Returns the dominant FFT bin index (1 .. kFftSize/2 - 1) from the last analyze().
    size_t peak_bin() const;

    float rms_energy() const;
    float bass_energy() const;
    float mid_energy() const;
    float treble_energy() const;

private:
    mutable std::mutex mutex_;
    std::array<float, kFftSize> ring_{};
    size_t write_pos_ = 0;

    std::array<float, kFftSize> waveform_{};
    std::array<float, kFftSize / 2> magnitudes_{};
    std::array<float, kDefaultBands> smoothed_bands_{};
    std::array<float, kFftSize> hann_{};

    size_t peak_bin_ = 0;
    float rms_ = 0.0f;
    float bass_ = 0.0f;
    float mid_ = 0.0f;
    float treble_ = 0.0f;
};

/// Renders a clean-room PSP XMB/VSH-style background & audio visualizer into an RGBA8888 framebuffer.
/// theme_rgb uses 0x00BBGGRR (AnyPSP/PSP ABGR byte order, matching SoftwareGeBackend).
void render_vsh_visualizer(std::vector<uint32_t>& rgba,
                           uint32_t width,
                           uint32_t height,
                           const AudioVisualizer& vis,
                           float time_sec,
                           VisualizerMode mode = VisualizerMode::WaveRibbon,
                           uint32_t theme_rgb = 0x00A85A18u);

} // namespace anypsp::audio
