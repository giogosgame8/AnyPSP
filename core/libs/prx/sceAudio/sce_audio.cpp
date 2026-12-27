#include "libs/prx/sceAudio/sce_audio.hpp"

#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

namespace anypsp::prx {
namespace {

// sceAudio error codes (PSPSDK pspaudio.h / PPSSPP ErrorCodes.h).
constexpr uint32_t kErrNotInit = 0x80260001u;       // SCE_ERROR_AUDIO_CHANNEL_NOT_INIT
constexpr uint32_t kErrBusy = 0x80260002u;          // SCE_ERROR_AUDIO_CHANNEL_BUSY
constexpr uint32_t kErrInvalidChannel = 0x80260003u; // SCE_ERROR_AUDIO_INVALID_CHANNEL
constexpr uint32_t kErrNoChannels = 0x80260005u;    // SCE_ERROR_AUDIO_NO_CHANNELS_AVAILABLE
constexpr uint32_t kErrInvalidSize = 0x80260006u;   // ...OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED
constexpr uint32_t kErrInvalidFormat = 0x80260007u; // SCE_ERROR_AUDIO_INVALID_FORMAT
constexpr uint32_t kErrNotReserved = 0x80260008u;   // SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED
constexpr uint32_t kErrNotOutput = 0x80260009u;     // SCE_ERROR_AUDIO_NOT_OUTPUT
constexpr uint32_t kErrInvalidFrequency = 0x8026000Au;
constexpr uint32_t kErrInvalidVolume = 0x8026000Bu;

constexpr int32_t kChannels = kAudioChannelCount;
constexpr int32_t kVirtualChannel = kChannels;
enum class VirtualOwner { None, Vaudio, Src, Output2 };
constexpr uint32_t kMinSamples = 64;
constexpr uint32_t kMaxSamples = 65472;
constexpr int32_t kFormatStereo = 0;
constexpr int32_t kFormatMono = 0x10;
constexpr int32_t kMaxVolume = 0xFFFF;

// Ring buffer between HLE output calls and the host audio device.
constexpr uint32_t kRingFrames = 65536; // stereo frames; fits the largest single PSP buffer (65472)
constexpr uint32_t kSlotCount = 4;
constexpr uint32_t kSlotFrames = 512;   // ~11.6 ms per waveOut buffer at 44.1 kHz

using Ownership = std::vector<std::pair<uint8_t, uint32_t>>; // (channel, frames)

uint32_t g_audio_freq = 44100;
std::atomic<uint32_t> g_master_gain{30};
int32_t g_audio_vol_offset = 0;
int32_t g_audio_routing_mode = 0;
int32_t g_audio_routing_vol_mode = 0;

/// sceAudio channel output engine: accepts stereo int16 PCM into a ring buffer and plays
/// it through Win32 waveOut when live output is enabled. Without a host device (Linux,
/// headless, or waveOutOpen failure) a virtual real-time clock consumes the ring so that
/// blocking-output pacing and rest-length queries behave the same way.
class AudioOutput {
public:
    AudioOutput() : last_drain_(std::chrono::steady_clock::now()) {}
    ~AudioOutput() { stop_device(); }

    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    void set_enabled(bool enabled) {
        bool stop = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (output_enabled_ == enabled) return;
            output_enabled_ = enabled;
            device_failed_ = false;
            stop = !enabled && device_active_;
        }
        if (stop) stop_device();
        // When enabling, the device opens lazily on the next reserve/output call.
    }

    bool enabled() {
        std::lock_guard<std::mutex> lock(mutex_);
        return output_enabled_;
    }

    void set_observer(AudioPcmObserver observer) {
        std::lock_guard<std::mutex> lock(mutex_);
        observer_ = std::move(observer);
    }

    uint32_t virtual_reserve(uint32_t count, uint32_t rate, uint32_t format, VirtualOwner owner) {
        if (owner == VirtualOwner::Vaudio) {
            if (count != 256 && count != 576 && count != 1024 && count != 1152 && count != 2048)
                return 0x80000104u;
        } else if (count < 17 || count > 4111) return kErrInvalidSize;
        // The driver accepts stereo virtual audio buffers.
        if (format != 2) return kErrInvalidFormat;
        if (rate == 0) rate = 44100;
        if (rate != 48000 && rate != 44100 && rate != 32000 && rate != 24000 &&
            rate != 22050 && rate != 16000 && rate != 12000 && rate != 11050 && rate != 8000)
            return kErrInvalidFrequency;
        std::lock_guard<std::mutex> lock(mutex_);
        auto& ch = channels_[kVirtualChannel];
        if (ch.reserved || ch.rest_frames)
            return owner == VirtualOwner::Vaudio ? 0x80000021u : 0x80268002u;
        ch.reserved = true;
        ch.sample_count = count;
        vaudio_rate_ = rate;
        virtual_owner_ = owner;
        return 0;
    }

    uint32_t virtual_release(VirtualOwner owner) {
        std::unique_lock<std::mutex> lock(mutex_);
        auto& ch = channels_[kVirtualChannel];
        if (!ch.reserved || virtual_owner_ != owner) return kErrNotReserved;
        if (owner != VirtualOwner::Vaudio && ch.rest_frames) return 0x80268002u;
        while (ch.rest_frames) {
            drain_virtual_locked();
            cv_.wait_for(lock, std::chrono::milliseconds(1));
        }
        ch = Channel{};
        virtual_owner_ = VirtualOwner::None;
        return 0;
    }

    uint32_t output2_length(uint32_t count) {
        if (count < 17 || count > 4111) return kErrInvalidSize;
        std::lock_guard<std::mutex> lock(mutex_);
        auto& ch = channels_[kVirtualChannel];
        if (!ch.reserved || virtual_owner_ != VirtualOwner::Output2) return kErrNotReserved;
        ch.sample_count = count;
        return 0;
    }

    uint32_t output2_rest() {
        std::lock_guard<std::mutex> lock(mutex_);
        drain_virtual_locked();
        if (!channels_[kVirtualChannel].reserved || virtual_owner_ != VirtualOwner::Output2)
            return kErrNotReserved;
        return static_cast<uint32_t>(static_cast<uint64_t>(channels_[kVirtualChannel].rest_frames)
            * vaudio_rate_ / sample_rate_);
    }

    uint32_t virtual_output(CpuContext* ctx, uint32_t volume, uint32_t address, VirtualOwner owner) {
        if (volume > 0x8000u) return kErrInvalidVolume;
        std::vector<int16_t> pcm;
        AudioPcmObserver observer_copy;
        uint32_t frames = 0;
        uint32_t count = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            auto& ch = channels_[kVirtualChannel];
            if (!ch.reserved || virtual_owner_ != owner) return kErrNotInit;
            count = ch.sample_count;
            frames = static_cast<uint32_t>((static_cast<uint64_t>(count) * sample_rate_ + vaudio_rate_ / 2) / vaudio_rate_);
            if (!frames || frames > kRingFrames) return kErrInvalidSize;
            while (true) {
                drain_virtual_locked();
                ensure_device_locked();
                if (!ch.reserved || virtual_owner_ != owner) return kErrNotInit;
                if (!ch.rest_frames && ring_count_ + frames <= kRingFrames) break;
                cv_.wait_for(lock, std::chrono::milliseconds(1));
            }
            std::vector<int16_t> input(static_cast<size_t>(count) * 2u, 0);
            if (address) {
                if (!ctx || !ctx->mem) return kErrNotOutput;
                try { ctx->mem->read_block(address, input.data(), input.size() * sizeof(int16_t)); }
                catch (const std::exception&) { return kErrNotOutput; }
            }
            pcm.resize(static_cast<size_t>(frames) * 2u);
            // Linear interpolation at the reserved source rate, with volume applied after interpolation.
            for (uint32_t i = 0; i < frames; ++i) {
                const uint64_t position = static_cast<uint64_t>(i) * vaudio_rate_;
                const uint32_t a = std::min(static_cast<uint32_t>(position / sample_rate_), count - 1);
                const uint32_t b = std::min(a + 1, count - 1);
                const uint32_t fraction = static_cast<uint32_t>(position % sample_rate_);
                for (uint32_t side = 0; side < 2; ++side) {
                    const int64_t value = static_cast<int64_t>(input[a * 2 + side]) * (sample_rate_ - fraction)
                        + static_cast<int64_t>(input[b * 2 + side]) * fraction;
                    pcm[i * 2 + side] = static_cast<int16_t>((value / sample_rate_) * volume / 0x8000
                        * g_master_gain.load() / 30);
                }
            }
            if (!push_ring_locked(kVirtualChannel, pcm.data(), frames)) return kErrBusy;
            observer_copy = observer_;
            cv_.notify_all();
        }
        if (observer_copy) observer_copy(pcm.data(), frames);
        return owner == VirtualOwner::Vaudio ? 0 : count;
    }

    void reset() {
        stop_device();
        std::lock_guard<std::mutex> lock(mutex_);
        channels_.fill(Channel{});
        virtual_owner_ = VirtualOwner::None;
        vaudio_rate_ = 44100;
        ring_read_ = 0;
        ring_count_ = 0;
        segments_.clear();
        frames_queued_total_ = 0;
        frames_played_total_ = 0;
        drain_credit_ = 0.0;
        last_drain_ = std::chrono::steady_clock::now();
        device_failed_ = false;
        sample_rate_ = 44100;
        g_audio_freq = 44100;
    }

    AudioOutputState state() {
        AudioOutputState s;
        std::lock_guard<std::mutex> lock(mutex_);
        drain_virtual_locked();
        s.output_enabled = output_enabled_;
        s.device_active = device_active_;
        s.sample_rate = sample_rate_;
        s.ring_capacity_frames = kRingFrames;
        s.queued_frames = ring_count_;
        s.frames_queued_total = frames_queued_total_;
        s.frames_played_total = frames_played_total_;
        for (int i = 0; i < kChannels; ++i) {
            s.channels[i].reserved = channels_[i].reserved;
            s.channels[i].sample_count = channels_[i].sample_count;
            s.channels[i].format = channels_[i].format;
            s.channels[i].rest_frames = channels_[i].rest_frames;
        }
        return s;
    }

    void set_sample_rate(uint32_t rate) {
        bool restart = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (rate == sample_rate_) return;
#ifdef _WIN32
            restart = device_active_ || device_handle_ != nullptr;
#else
            restart = device_active_;
#endif
            if (!restart) {
                sample_rate_ = rate;
                last_drain_ = std::chrono::steady_clock::now();
                drain_credit_ = 0.0;
                return;
            }
        }
        stop_device();
        std::lock_guard<std::mutex> lock(mutex_);
        sample_rate_ = rate;
    }

    uint32_t ch_reserve(int32_t channel, uint32_t sample_count, int32_t format) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (channel < 0) {
            // PSP_AUDIO_NEXT_CHANNEL (-1): search downward from channel 7 for a channel
            // that is neither reserved nor still playing out a released buffer.
            channel = -1;
            for (int i = kChannels - 1; i >= 0; --i) {
                if (!channels_[i].reserved && channels_[i].rest_frames == 0) {
                    channel = i;
                    break;
                }
            }
            if (channel < 0) return kErrNoChannels;
        } else if (channel >= kChannels) {
            return kErrInvalidChannel;
        }
        if (channels_[channel].reserved) return kErrInvalidChannel;
        if (sample_count < kMinSamples || sample_count > kMaxSamples ||
            (sample_count & 63u) != 0u) {
            return kErrInvalidSize;
        }
        if (format != kFormatStereo && format != kFormatMono) {
            return kErrInvalidFormat;
        }
        channels_[channel].reserved = true;
        channels_[channel].sample_count = sample_count;
        channels_[channel].format = static_cast<uint32_t>(format);
        channels_[channel].volume_left = 0;
        channels_[channel].volume_right = 0;
        ensure_device_locked();
        return static_cast<uint32_t>(channel);
    }

    uint32_t ch_release(int32_t channel) {
        if (channel < 0 || channel >= kChannels) return kErrInvalidChannel;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!channels_[channel].reserved) return kErrNotReserved;
        // Only the reservation goes away; frames already queued keep playing out.
        channels_[channel].reserved = false;
        channels_[channel].sample_count = 0;
        return 0;
    }

    uint32_t set_data_len(int32_t channel, uint32_t len) {
        if (channel < 0 || channel >= kChannels) return kErrInvalidChannel;
        if (len < kMinSamples || len > kMaxSamples || (len & 63u) != 0u) return kErrInvalidSize;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!channels_[channel].reserved) return kErrNotReserved;
        channels_[channel].sample_count = len;
        return 0;
    }

    uint32_t set_config(int32_t channel, int32_t format) {
        if (channel < 0 || channel >= kChannels) return kErrInvalidChannel;
        if (format != kFormatStereo && format != kFormatMono) return kErrInvalidFormat;
        std::lock_guard<std::mutex> lock(mutex_);
        if (channels_[channel].rest_frames != 0) return kErrBusy;
        if (!channels_[channel].reserved) return kErrNotReserved;
        channels_[channel].format = static_cast<uint32_t>(format);
        return 0;
    }

    uint32_t set_channel_volume(int32_t channel, int32_t left, int32_t right) {
        if (left > kMaxVolume || right > kMaxVolume) return kErrInvalidVolume;
        if (channel < 0 || channel >= kChannels) return kErrInvalidChannel;
        std::lock_guard<std::mutex> lock(mutex_);
        // No reservation check; a negative volume leaves that side unchanged.
        if (left >= 0) channels_[channel].volume_left = left;
        if (right >= 0) channels_[channel].volume_right = right;
        return 0;
    }

    int32_t rest_len(int32_t channel) {
        if (channel < 0 || channel >= kChannels) return static_cast<int32_t>(kErrInvalidChannel);
        std::lock_guard<std::mutex> lock(mutex_);
        drain_virtual_locked();
        return static_cast<int32_t>(channels_[channel].rest_frames);
    }

    uint32_t output(CpuContext* ctx, int32_t channel, int32_t left_vol, int32_t right_vol,
                    uint32_t buf_addr, bool blocking) {
        if (channel < 0 || channel >= kChannels) return kErrInvalidChannel;
        if (left_vol > kMaxVolume || right_vol > kMaxVolume) return kErrInvalidVolume;

        std::vector<int16_t> input;
        std::vector<int16_t> stereo;
        AudioPcmObserver observer_copy;
        uint32_t frames = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!channels_[channel].reserved) return kErrNotInit;
            frames = channels_[channel].sample_count;
            if (frames == 0 || frames > kRingFrames) return kErrInvalidSize;
            const bool mono = (channels_[channel].format == static_cast<uint32_t>(kFormatMono));

            if (blocking) {
                // A channel plays one buffer at a time: wait until the previous buffer has
                // finished playing and the ring has room for the new one.
                for (;;) {
                    drain_virtual_locked();
                    ensure_device_locked();
                    if (!channels_[channel].reserved) return kErrNotInit;
                    if (channels_[channel].rest_frames == 0 && ring_count_ + frames <= kRingFrames) {
                        break;
                    }
                    cv_.wait_for(lock, std::chrono::milliseconds(1));
                }
            } else {
                drain_virtual_locked();
                if (channels_[channel].rest_frames != 0) return kErrBusy;
                if (ring_count_ + frames > kRingFrames) return kErrBusy;
                ensure_device_locked();
            }

            // Pull the guest PCM buffer (stereo: 2 samples/frame, mono: 1 sample/frame).
            if (buf_addr == 0) {
                // A null pointer is accepted as silence and still occupies the channel for
                // one buffer's worth of samples.
                input.assign(static_cast<size_t>(frames) * (mono ? 1u : 2u), 0);
            } else {
                if (ctx == nullptr || ctx->mem == nullptr) return kErrNotOutput;
                input.resize(static_cast<size_t>(frames) * (mono ? 1u : 2u));
                try {
                    ctx->mem->read_block(buf_addr, input.data(), input.size() * sizeof(int16_t));
                } catch (const std::exception&) {
                    return kErrNotOutput;
                }
            }

            // A negative volume means "leave that side unchanged".
            if (left_vol >= 0) channels_[channel].volume_left = left_vol;
            if (right_vol >= 0) channels_[channel].volume_right = right_vol;
            const uint32_t master = g_master_gain.load();
            const int32_t eff_left = channels_[channel].volume_left * static_cast<int32_t>(master) / 30;
            const int32_t eff_right = channels_[channel].volume_right * static_cast<int32_t>(master) / 30;

            // Convert to interleaved stereo int16 with per-channel volume scaling.
            stereo.resize(static_cast<size_t>(frames) * 2u);
            auto scale = [](int16_t sample, int32_t vol) -> int16_t {
                const int64_t v = (static_cast<int64_t>(sample) * static_cast<int64_t>(vol)) >> 15;
                if (v > 32767) return 32767;
                if (v < -32768) return -32768;
                return static_cast<int16_t>(v);
            };
            for (uint32_t i = 0; i < frames; ++i) {
                const int16_t l = mono ? input[i] : input[static_cast<size_t>(i) * 2u];
                const int16_t r = mono ? input[i] : input[static_cast<size_t>(i) * 2u + 1u];
                stereo[static_cast<size_t>(i) * 2u] = scale(l, eff_left);
                stereo[static_cast<size_t>(i) * 2u + 1u] = scale(r, eff_right);
            }

            if (!push_ring_locked(static_cast<uint8_t>(channel), stereo.data(), frames)) {
                return kErrBusy;
            }
            observer_copy = observer_;
            cv_.notify_all();
        }
        if (observer_copy) observer_copy(stereo.data(), frames);
        return frames;
    }

private:
    struct Channel {
        bool reserved = false;
        uint32_t sample_count = 0;
        uint32_t format = 0;
        int32_t volume_left = 0;
        int32_t volume_right = 0;
        uint32_t rest_frames = 0; // frames owned by this channel not yet played
    };

    struct Segment {
        uint8_t channel = 0;
        uint32_t frames = 0;
    };

#ifdef _WIN32
    struct Slot {
        WAVEHDR hdr{};
        std::array<int16_t, kSlotFrames * 2> pcm{};
        Ownership ownership;
        bool busy = false;
    };
#endif

    // ---- ring buffer helpers (mutex held) ----

    bool push_ring_locked(uint8_t channel, const int16_t* pcm, uint32_t frames) {
        if (ring_count_ + frames > kRingFrames) return false;
        const uint32_t write_pos = (ring_read_ + ring_count_) % kRingFrames;
        const uint32_t first = std::min(frames, kRingFrames - write_pos);
        std::memcpy(ring_.data() + static_cast<size_t>(write_pos) * 2u, pcm,
                    static_cast<size_t>(first) * 2u * sizeof(int16_t));
        if (frames > first) {
            std::memcpy(ring_.data(), pcm + static_cast<size_t>(first) * 2u,
                        static_cast<size_t>(frames - first) * 2u * sizeof(int16_t));
        }
        ring_count_ += frames;
        if (!segments_.empty() && segments_.back().channel == channel) {
            segments_.back().frames += frames;
        } else {
            segments_.push_back(Segment{channel, frames});
        }
        channels_[channel].rest_frames += frames;
        frames_queued_total_ += frames;
        return true;
    }

    // Removes `frames` from the ring front. With `ownership` set, the channel ownership
    // is moved to the caller (the host device accounts it when the buffer completes);
    // with `ownership == nullptr` the frames are accounted as played immediately.
    uint32_t pop_ring_locked(uint32_t frames, int16_t* dst, Ownership* ownership) {
        frames = std::min(frames, ring_count_);
        if (frames == 0) return 0;
        const uint32_t first = std::min(frames, kRingFrames - ring_read_);
        if (dst != nullptr) {
            std::memcpy(dst, ring_.data() + static_cast<size_t>(ring_read_) * 2u,
                        static_cast<size_t>(first) * 2u * sizeof(int16_t));
            if (frames > first) {
                std::memcpy(dst + static_cast<size_t>(first) * 2u, ring_.data(),
                            static_cast<size_t>(frames - first) * 2u * sizeof(int16_t));
            }
        }
        ring_read_ = (ring_read_ + frames) % kRingFrames;
        ring_count_ -= frames;
        uint32_t remaining = frames;
        while (remaining > 0 && !segments_.empty()) {
            Segment& seg = segments_.front();
            const uint32_t n = std::min(remaining, seg.frames);
            if (ownership != nullptr) {
                ownership->emplace_back(seg.channel, n);
            } else {
                channels_[seg.channel].rest_frames -= std::min(channels_[seg.channel].rest_frames, n);
                frames_played_total_ += n;
            }
            seg.frames -= n;
            remaining -= n;
            if (seg.frames == 0) segments_.pop_front();
        }
        return frames;
    }

    // No host device: consume the ring at the configured sample rate in real time so
    // rest lengths and blocking calls behave like real playback.
    void drain_virtual_locked() {
        if (device_active_) return;
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - last_drain_).count();
        last_drain_ = now;
        if (elapsed <= 0.0) return;
        drain_credit_ += elapsed * static_cast<double>(sample_rate_);
        if (drain_credit_ < 1.0) return;
        const uint32_t due = static_cast<uint32_t>(drain_credit_);
        drain_credit_ -= static_cast<double>(due);
        const uint32_t frames = std::min(due, ring_count_);
        if (frames > 0) pop_ring_locked(frames, nullptr, nullptr);
        if (due > frames) drain_credit_ = 0.0; // silence does not bank playback time
    }

    // ---- host device (Win32 waveOut, no-op elsewhere) ----

    bool ensure_device_locked() {
#ifdef _WIN32
        if (!output_enabled_ || device_active_ || device_failed_) return device_active_;
        if (device_handle_ != nullptr) return device_active_;
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = sample_rate_;
        fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 4;
        fmt.nAvgBytesPerSec = sample_rate_ * 4u;
        fmt.cbSize = 0;
        HWAVEOUT h = nullptr;
        if (waveOutOpen(&h, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || h == nullptr) {
            device_handle_ = nullptr;
            device_active_ = false;
            device_failed_ = true; // safe no-op fallback to the virtual clock
            return false;
        }
        device_handle_ = h;
        for (auto& slot : slots_) {
            slot.hdr = WAVEHDR{};
            slot.ownership.clear();
            slot.busy = false;
        }
        feeder_stop_.store(false);
        device_active_ = true;
        last_drain_ = std::chrono::steady_clock::now();
        drain_credit_ = 0.0;
        feeder_ = std::thread([this] { feeder_loop(); });
        return true;
#else
        return false;
#endif
    }

#ifdef _WIN32
    void feeder_loop() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!feeder_stop_.load()) {
            pump_device_locked();
            cv_.wait_for(lock, std::chrono::milliseconds(2));
        }
    }

    void pump_device_locked() {
        if (!device_active_ || device_handle_ == nullptr) return;
        HWAVEOUT h = static_cast<HWAVEOUT>(device_handle_);
        bool changed = false;

        // Reap completed buffers first: their frames have now actually been played.
        for (auto& slot : slots_) {
            if (!slot.busy || (slot.hdr.dwFlags & WHDR_DONE) == 0) continue;
            waveOutUnprepareHeader(h, &slot.hdr, sizeof(WAVEHDR));
            for (const auto& own : slot.ownership) {
                channels_[own.first].rest_frames -= std::min(channels_[own.first].rest_frames, own.second);
                frames_played_total_ += own.second;
            }
            slot.ownership.clear();
            slot.busy = false;
            slot.hdr = WAVEHDR{};
            changed = true;
        }

        // Fill free slots from the ring. While a buffer is already playing, wait for a
        // full chunk so the device is fed with reasonably sized blocks.
        bool any_busy = false;
        for (const auto& slot : slots_) any_busy = any_busy || slot.busy;
        for (auto& slot : slots_) {
            if (slot.busy || ring_count_ == 0) continue;
            if (any_busy && ring_count_ < kSlotFrames) break;
            const uint32_t frames = std::min(kSlotFrames, ring_count_);
            slot.ownership.clear();
            pop_ring_locked(frames, slot.pcm.data(), &slot.ownership);
            slot.hdr = WAVEHDR{};
            slot.hdr.lpData = reinterpret_cast<LPSTR>(slot.pcm.data());
            slot.hdr.dwBufferLength = frames * 2u * sizeof(int16_t);
            if (waveOutPrepareHeader(h, &slot.hdr, sizeof(WAVEHDR)) == MMSYSERR_NOERROR &&
                waveOutWrite(h, &slot.hdr, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
                slot.busy = true;
            } else {
                // Device rejected the buffer: account it as played so waiters don't stall.
                for (const auto& own : slot.ownership) {
                    channels_[own.first].rest_frames -= std::min(channels_[own.first].rest_frames, own.second);
                    frames_played_total_ += own.second;
                }
                slot.ownership.clear();
                waveOutUnprepareHeader(h, &slot.hdr, sizeof(WAVEHDR));
                slot.hdr = WAVEHDR{};
            }
            any_busy = true;
            changed = true;
        }

        if (changed) cv_.notify_all();
    }
#endif

    void stop_device() {
#ifdef _WIN32
        std::thread feeder;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            feeder_stop_.store(true);
            if (feeder_.joinable()) feeder = std::move(feeder_);
            device_active_ = false;
        }
        cv_.notify_all();
        if (feeder.joinable()) feeder.join();
        std::lock_guard<std::mutex> lock(mutex_);
        if (device_handle_ != nullptr) {
            HWAVEOUT h = static_cast<HWAVEOUT>(device_handle_);
            waveOutReset(h);
            for (auto& slot : slots_) {
                if (slot.busy || (slot.hdr.dwFlags & WHDR_PREPARED) != 0) {
                    waveOutUnprepareHeader(h, &slot.hdr, sizeof(WAVEHDR));
                }
                for (const auto& own : slot.ownership) {
                    channels_[own.first].rest_frames -=
                        std::min(channels_[own.first].rest_frames, own.second);
                    frames_played_total_ += own.second;
                }
                slot.ownership.clear();
                slot.busy = false;
                slot.hdr = WAVEHDR{};
            }
            waveOutClose(h);
            device_handle_ = nullptr;
        }
        last_drain_ = std::chrono::steady_clock::now();
        drain_credit_ = 0.0;
#endif
    }

    std::mutex mutex_;
    std::condition_variable cv_;

    bool output_enabled_ = false; // live host output requested
    bool device_active_ = false;  // real device consuming the ring
    bool device_failed_ = false;  // waveOutOpen failed; stay on the virtual clock
    uint32_t sample_rate_ = 44100;

    std::array<Channel, kChannels + 1> channels_{};
    uint32_t vaudio_rate_ = 44100;
    VirtualOwner virtual_owner_ = VirtualOwner::None;
    std::vector<int16_t> ring_ = std::vector<int16_t>(static_cast<size_t>(kRingFrames) * 2u);
    uint32_t ring_read_ = 0;
    uint32_t ring_count_ = 0;
    std::deque<Segment> segments_;

    uint64_t frames_queued_total_ = 0;
    uint64_t frames_played_total_ = 0;

    std::chrono::steady_clock::time_point last_drain_;
    double drain_credit_ = 0.0;

    AudioPcmObserver observer_;

#ifdef _WIN32
    void* device_handle_ = nullptr;
    std::array<Slot, kSlotCount> slots_{};
    std::thread feeder_;
    std::atomic<bool> feeder_stop_{false};
#endif
};

AudioOutput& audio() {
    static AudioOutput instance;
    return instance;
}

void sceVaudioChReserve(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_reserve(ctx->r[4], ctx->r[5], ctx->r[6], VirtualOwner::Vaudio);
}
void sceVaudioChRelease(CpuContext* ctx) { ctx->r[2] = audio().virtual_release(VirtualOwner::Vaudio); }
void sceVaudioOutputBlocking(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_output(ctx, ctx->r[4], ctx->r[5], VirtualOwner::Vaudio);
}
void sceVaudioSetEffectType(CpuContext* ctx) {
    if (ctx->r[4] >= 5) ctx->r[2] = 0x80000107u;
    else if (ctx->r[4] != 0) ctx->r[2] = 0x80000001u; // ME effects are not emulated.
    else ctx->r[2] = 0;
}
void sceVaudioSetAlcMode(CpuContext* ctx) {
    if (ctx->r[4] >= 2) ctx->r[2] = 0x80000107u;
    else if (ctx->r[4] != 0) ctx->r[2] = 0x80000001u; // ME normalization is not emulated.
    else ctx->r[2] = 0;
}

void sceAudioChReserve(CpuContext* ctx) {
    ctx->r[2] = audio().ch_reserve(static_cast<int32_t>(ctx->r[4]), ctx->r[5],
                                   static_cast<int32_t>(ctx->r[6]));
}

void sceAudioChRelease(CpuContext* ctx) {
    ctx->r[2] = audio().ch_release(static_cast<int32_t>(ctx->r[4]));
}

void sceAudioOutputBlocking(CpuContext* ctx) {
    const int32_t vol = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = audio().output(ctx, static_cast<int32_t>(ctx->r[4]), vol, vol, ctx->r[6], true);
}

void sceAudioOutput(CpuContext* ctx) {
    const int32_t vol = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = audio().output(ctx, static_cast<int32_t>(ctx->r[4]), vol, vol, ctx->r[6], false);
}

void sceAudioOutputPanned(CpuContext* ctx) {
    ctx->r[2] = audio().output(ctx, static_cast<int32_t>(ctx->r[4]),
                               static_cast<int32_t>(ctx->r[5]), static_cast<int32_t>(ctx->r[6]),
                               ctx->r[7], false);
}

void sceAudioOutputPannedBlocking(CpuContext* ctx) {
    ctx->r[2] = audio().output(ctx, static_cast<int32_t>(ctx->r[4]),
                               static_cast<int32_t>(ctx->r[5]), static_cast<int32_t>(ctx->r[6]),
                               ctx->r[7], true);
}

void sceAudioChangeChannelVolume(CpuContext* ctx) {
    ctx->r[2] = audio().set_channel_volume(static_cast<int32_t>(ctx->r[4]),
                                           static_cast<int32_t>(ctx->r[5]),
                                           static_cast<int32_t>(ctx->r[6]));
}

void sceAudioChangeChannelConfig(CpuContext* ctx) {
    ctx->r[2] = audio().set_config(static_cast<int32_t>(ctx->r[4]), static_cast<int32_t>(ctx->r[5]));
}

void sceAudioGetChannelRestLen(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(audio().rest_len(static_cast<int32_t>(ctx->r[4])));
}

void sceAudioGetChannelRestLength(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(audio().rest_len(static_cast<int32_t>(ctx->r[4])));
}

void sceAudioSetChannelDataLen(CpuContext* ctx) {
    ctx->r[2] = audio().set_data_len(static_cast<int32_t>(ctx->r[4]), ctx->r[5]);
}

void sceAudioSRCChReserve(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_reserve(ctx->r[4], ctx->r[5], ctx->r[6], VirtualOwner::Src);
}
void sceAudioSRCChRelease(CpuContext* ctx) { ctx->r[2] = audio().virtual_release(VirtualOwner::Src); }
void sceAudioSRCOutputBlocking(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_output(ctx, ctx->r[4], ctx->r[5], VirtualOwner::Src);
}
void sceAudioSRCInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInputInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInput(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioGetInputLength(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutput2GetRestSample(CpuContext* ctx) { ctx->r[2] = audio().output2_rest(); }

void sceAudioInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioEnd(CpuContext* ctx) {
    reset_audio_output();
    ctx->r[2] = 0;
}
void sceAudioInputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInputInitEx(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioLoopbackTest(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOneshotOutput(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutput2Reserve(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_reserve(ctx->r[4], 44100, 2, VirtualOwner::Output2);
}
void sceAudioOutput2Release(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_release(VirtualOwner::Output2);
}
void sceAudioOutput2ChangeLength(CpuContext* ctx) {
    ctx->r[2] = audio().output2_length(ctx->r[4]);
}
void sceAudioOutput2OutputBlocking(CpuContext* ctx) {
    ctx->r[2] = audio().virtual_output(ctx, ctx->r[4], ctx->r[5], VirtualOwner::Output2);
}
void sceAudioPollInputEnd(CpuContext* ctx) { ctx->r[2] = 1; }
void sceAudioWaitInputEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioRoutingGetMode(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_audio_routing_mode);
}
void sceAudioRoutingSetMode(CpuContext* ctx) {
    const int32_t prev = g_audio_routing_mode;
    g_audio_routing_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = static_cast<uint32_t>(prev);
}
void sceAudioRoutingGetVolumeMode(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_audio_routing_vol_mode);
}
void sceAudioRoutingSetVolumeMode(CpuContext* ctx) {
    const int32_t prev = g_audio_routing_vol_mode;
    g_audio_routing_vol_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = static_cast<uint32_t>(prev);
}
void sceAudioSetFrequency(CpuContext* ctx) {
    const uint32_t freq = ctx->r[4];
    if (freq == 44100u || freq == 48000u) {
        g_audio_freq = freq;
        audio().set_sample_rate(freq);
        ctx->r[2] = 0;
    } else {
        ctx->r[2] = kErrInvalidFrequency;
    }
}
void sceAudioSetVolumeOffset(CpuContext* ctx) {
    g_audio_vol_offset = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

} // namespace

AudioOutputState get_audio_state() { return audio().state(); }
void set_audio_output_enabled(bool enabled) { audio().set_enabled(enabled); }
bool is_audio_output_enabled() { return audio().enabled(); }
void set_audio_pcm_observer(AudioPcmObserver observer) { audio().set_observer(std::move(observer)); }
void set_audio_master_volume(uint32_t volume, bool muted) {
    g_master_gain.store(muted ? 0u : std::min(volume, 30u));
}
void reset_audio_output() { audio().reset(); }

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
}

void register_sce_audio(nid::NidRegistry& reg) {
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
    // sceAudio_driver (28 named APIs wired directly to the real sceAudio waveOut engine)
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
