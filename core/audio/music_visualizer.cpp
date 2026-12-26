#include "audio/music_visualizer.hpp"

#include <algorithm>
#include <cmath>
#include <complex>

namespace anypsp::audio {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

void fft_radix2(std::array<std::complex<float>, AudioVisualizer::kFftSize>& a) {
    constexpr size_t N = AudioVisualizer::kFftSize;
    // Bit-reversal permutation
    size_t j = 0;
    for (size_t i = 1; i < N; ++i) {
        size_t bit = N >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    // Iterative butterfly stages
    for (size_t len = 2; len <= N; len <<= 1) {
        const float angle = -kTwoPi / static_cast<float>(len);
        const std::complex<float> wlen(std::cos(angle), std::sin(angle));
        for (size_t i = 0; i < N; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<float> u = a[i + k];
                const std::complex<float> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

uint32_t pack_rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255u) {
    r = std::min<uint32_t>(255u, r);
    g = std::min<uint32_t>(255u, g);
    b = std::min<uint32_t>(255u, b);
    a = std::min<uint32_t>(255u, a);
    return (a << 24) | (b << 16) | (g << 8) | r;
}

uint32_t blend_additive(uint32_t dst, uint32_t r, uint32_t g, uint32_t b, float alpha) {
    const float dr = static_cast<float>(dst & 0xFFu);
    const float dg = static_cast<float>((dst >> 8) & 0xFFu);
    const float db = static_cast<float>((dst >> 16) & 0xFFu);
    const uint32_t nr = static_cast<uint32_t>(std::clamp(dr + static_cast<float>(r) * alpha, 0.0f, 255.0f));
    const uint32_t ng = static_cast<uint32_t>(std::clamp(dg + static_cast<float>(g) * alpha, 0.0f, 255.0f));
    const uint32_t nb = static_cast<uint32_t>(std::clamp(db + static_cast<float>(b) * alpha, 0.0f, 255.0f));
    return pack_rgba(nr, ng, nb, 255u);
}

} // namespace

AudioVisualizer::AudioVisualizer() {
    for (size_t i = 0; i < kFftSize; ++i) {
        hann_[i] = 0.5f * (1.0f - std::cos(kTwoPi * static_cast<float>(i) /
                                           static_cast<float>(kFftSize - 1)));
    }
}

void AudioVisualizer::push_pcm_stereo_i16(const int16_t* samples, size_t frames) {
    if (!samples || frames == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    constexpr float kScale = 1.0f / 32768.0f;
    for (size_t i = 0; i < frames; ++i) {
        const float l = static_cast<float>(samples[i * 2u]) * kScale;
        const float r = static_cast<float>(samples[i * 2u + 1u]) * kScale;
        ring_[write_pos_] = 0.5f * (l + r);
        write_pos_ = (write_pos_ + 1u) % kFftSize;
    }
}

void AudioVisualizer::analyze() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::array<std::complex<float>, kFftSize> buf{};
    float sum_sq = 0.0f;

    for (size_t i = 0; i < kFftSize; ++i) {
        const float s = ring_[(write_pos_ + i) % kFftSize];
        waveform_[i] = s;
        sum_sq += s * s;
        buf[i] = std::complex<float>(s * hann_[i], 0.0f);
    }
    rms_ = std::sqrt(sum_sq / static_cast<float>(kFftSize));

    fft_radix2(buf);

    constexpr float kNorm = 2.0f / static_cast<float>(kFftSize);
    float max_mag = 0.0f;
    size_t best_bin = 0;
    for (size_t i = 0; i < kFftSize / 2; ++i) {
        const float mag = std::abs(buf[i]) * kNorm * 2.0f; // compensate Hann coherent gain (~0.5)
        magnitudes_[i] = std::min(1.0f, mag);
        if (i >= 1 && mag > max_mag) {
            max_mag = mag;
            best_bin = i;
        }
    }
    peak_bin_ = best_bin;

    auto avg_range = [&](size_t lo, size_t hi) -> float {
        lo = std::min(lo, kFftSize / 2);
        hi = std::min(hi, kFftSize / 2);
        if (hi <= lo) return 0.0f;
        float acc = 0.0f;
        for (size_t i = lo; i < hi; ++i) acc += magnitudes_[i];
        return std::min(1.0f, acc / static_cast<float>(hi - lo));
    };

    bass_ = avg_range(1, 8);
    mid_ = avg_range(8, 32);
    treble_ = avg_range(32, 96);

    // Log-spaced 16-band spectrum with fast attack / smooth release
    for (size_t b = 0; b < kDefaultBands; ++b) {
        const float t0 = static_cast<float>(b) / static_cast<float>(kDefaultBands);
        const float t1 = static_cast<float>(b + 1) / static_cast<float>(kDefaultBands);
        const size_t lo = std::max<size_t>(1, static_cast<size_t>(std::pow(static_cast<float>(kFftSize / 2), t0)));
        const size_t hi = std::max<size_t>(lo + 1, static_cast<size_t>(std::pow(static_cast<float>(kFftSize / 2), t1)));
        const float raw = avg_range(lo, hi);
        if (raw >= smoothed_bands_[b]) {
            smoothed_bands_[b] = raw;
        } else {
            smoothed_bands_[b] = smoothed_bands_[b] * 0.82f + raw * 0.18f;
        }
    }
}

void AudioVisualizer::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    ring_.fill(0.0f);
    write_pos_ = 0;
    waveform_.fill(0.0f);
    magnitudes_.fill(0.0f);
    smoothed_bands_.fill(0.0f);
    peak_bin_ = 0;
    rms_ = 0.0f;
    bass_ = 0.0f;
    mid_ = 0.0f;
    treble_ = 0.0f;
}

std::array<float, AudioVisualizer::kFftSize> AudioVisualizer::waveform() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return waveform_;
}

std::vector<float> AudioVisualizer::spectrum_bands(size_t band_count) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (band_count == 0) return {};
    if (band_count == kDefaultBands) {
        return std::vector<float>(smoothed_bands_.begin(), smoothed_bands_.end());
    }
    std::vector<float> out(band_count, 0.0f);
    for (size_t i = 0; i < band_count; ++i) {
        const size_t src = (i * kDefaultBands) / band_count;
        out[i] = smoothed_bands_[std::min(src, kDefaultBands - 1)];
    }
    return out;
}

size_t AudioVisualizer::peak_bin() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return peak_bin_;
}

float AudioVisualizer::rms_energy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rms_;
}

float AudioVisualizer::bass_energy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bass_;
}

float AudioVisualizer::mid_energy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mid_;
}

float AudioVisualizer::treble_energy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return treble_;
}

void render_vsh_visualizer(std::vector<uint32_t>& rgba,
                           uint32_t width,
                           uint32_t height,
                           const AudioVisualizer& vis,
                           float time_sec,
                           VisualizerMode mode,
                           uint32_t theme_rgb) {
    if (width == 0 || height == 0) return;
    rgba.resize(static_cast<size_t>(width) * height);

    const float tr = static_cast<float>(theme_rgb & 0xFFu);
    const float tg = static_cast<float>((theme_rgb >> 8) & 0xFFu);
    const float tb = static_cast<float>((theme_rgb >> 16) & 0xFFu);
    const float bass = vis.bass_energy();
    const float rms = vis.rms_energy();
    const float energy = std::clamp(0.25f + bass * 0.9f + rms * 0.5f, 0.0f, 1.5f);

    // 1. Classic PSP XMB-inspired diagonal silk gradient backdrop
    const float inv_w = 1.0f / static_cast<float>(width);
    const float inv_h = 1.0f / static_cast<float>(height);
    for (uint32_t y = 0; y < height; ++y) {
        const float fy = static_cast<float>(y) * inv_h;
        for (uint32_t x = 0; x < width; ++x) {
            const float fx = static_cast<float>(x) * inv_w;
            const float sheen = 0.35f + 0.65f * std::sin(fx * 2.2f + fy * 1.4f + time_sec * 0.25f) * 0.5f + 0.3f * (1.0f - fy);
            const float pulse = 1.0f + bass * 0.22f * (1.0f - std::abs(fy - 0.5f) * 1.6f);
            const uint32_t r = static_cast<uint32_t>(std::clamp(tr * sheen * pulse, 0.0f, 255.0f));
            const uint32_t g = static_cast<uint32_t>(std::clamp(tg * sheen * pulse, 0.0f, 255.0f));
            const uint32_t b = static_cast<uint32_t>(std::clamp(tb * sheen * pulse, 0.0f, 255.0f));
            rgba[static_cast<size_t>(y) * width + x] = pack_rgba(r, g, b, 255u);
        }
    }

    // 2. Dual-layer translucent XMB ribbon wave (always active, amplified in WaveRibbon mode)
    const float wave_gain = (mode == VisualizerMode::WaveRibbon) ? (26.0f * energy) : (12.0f * energy);
    for (int layer = 0; layer < 2; ++layer) {
        const float phase = time_sec * (layer == 0 ? 0.9f : -0.6f) + static_cast<float>(layer) * 1.8f;
        const float freq = (layer == 0) ? 4.2f : 3.1f;
        const float base_y = static_cast<float>(height) * (layer == 0 ? 0.56f : 0.62f);
        const float ribbon_half = (layer == 0) ? 22.0f : 16.0f;
        for (uint32_t x = 0; x < width; ++x) {
            const float fx = static_cast<float>(x) * inv_w;
            const float cy = base_y + std::sin(fx * freq + phase) * wave_gain
                                    + std::sin(fx * (freq * 1.9f) - phase * 1.3f) * (wave_gain * 0.35f);
            const int32_t y0 = std::max<int32_t>(0, static_cast<int32_t>(cy - ribbon_half));
            const int32_t y1 = std::min<int32_t>(static_cast<int32_t>(height) - 1, static_cast<int32_t>(cy + ribbon_half));
            for (int32_t y = y0; y <= y1; ++y) {
                const float d = std::abs(static_cast<float>(y) - cy) / ribbon_half;
                const float falloff = (1.0f - d) * (1.0f - d);
                const float alpha = falloff * (layer == 0 ? 0.34f : 0.22f);
                uint32_t& px = rgba[static_cast<size_t>(y) * width + x];
                px = blend_additive(px, 220u, 235u, 255u, alpha);
            }
        }
    }

    // 3. Mode-specific audio visualizer overlay
    if (mode == VisualizerMode::SpectrumBars) {
        const auto bands = vis.spectrum_bands(16);
        const uint32_t margin_x = width / 12u;
        const uint32_t usable_w = width - margin_x * 2u;
        const uint32_t slot_w = usable_w / static_cast<uint32_t>(bands.size());
        const uint32_t bar_w = std::max<uint32_t>(4u, slot_w - 6u);
        const uint32_t base_y = height - 28u;
        const uint32_t max_h = (height * 55u) / 100u;
        for (size_t i = 0; i < bands.size(); ++i) {
            const uint32_t bx = margin_x + static_cast<uint32_t>(i) * slot_w + 3u;
            const uint32_t bh = std::max<uint32_t>(4u, static_cast<uint32_t>(bands[i] * static_cast<float>(max_h)));
            const uint32_t top_y = (bh < base_y) ? (base_y - bh) : 0u;
            for (uint32_t y = top_y; y < base_y; ++y) {
                const float grad = 1.0f - static_cast<float>(y - top_y) / static_cast<float>(std::max<uint32_t>(1u, bh));
                const float alpha = 0.50f + 0.45f * grad;
                for (uint32_t x = bx; x < std::min<uint32_t>(width, bx + bar_w); ++x) {
                    uint32_t& px = rgba[static_cast<size_t>(y) * width + x];
                    px = blend_additive(px, 180u + static_cast<uint32_t>(grad * 75.0f), 225u, 255u, alpha);
                }
            }
            // Bright peak cap
            const uint32_t cap_y = (top_y >= 4u) ? (top_y - 4u) : 0u;
            for (uint32_t y = cap_y; y < std::min<uint32_t>(height, cap_y + 2u); ++y) {
                for (uint32_t x = bx; x < std::min<uint32_t>(width, bx + bar_w); ++x) {
                    rgba[static_cast<size_t>(y) * width + x] = pack_rgba(255u, 255u, 255u, 255u);
                }
            }
        }
    } else if (mode == VisualizerMode::Oscilloscope) {
        const auto wf = vis.waveform();
        const float mid_y = static_cast<float>(height) * 0.5f;
        const float amp_y = static_cast<float>(height) * 0.34f;
        for (uint32_t x = 0; x < width; ++x) {
            const size_t idx = (static_cast<size_t>(x) * (AudioVisualizer::kFftSize - 1)) / std::max<uint32_t>(1u, width - 1);
            const float cy = mid_y - wf[idx] * amp_y;
            const int32_t y0 = std::max<int32_t>(0, static_cast<int32_t>(cy - 4.0f));
            const int32_t y1 = std::min<int32_t>(static_cast<int32_t>(height) - 1, static_cast<int32_t>(cy + 4.0f));
            for (int32_t y = y0; y <= y1; ++y) {
                const float d = std::abs(static_cast<float>(y) - cy) / 4.0f;
                const float alpha = (1.0f - d) * 0.90f;
                uint32_t& px = rgba[static_cast<size_t>(y) * width + x];
                px = blend_additive(px, 240u, 250u, 255u, alpha);
            }
        }
    }
}

} // namespace anypsp::audio
