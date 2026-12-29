#pragma once

#include "libs/prx/sceAudio/host_audio.hpp"
#include "libs/prx/sceAudio/sce_audio.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

/// The sound output of the PSP: eight channels, which a mixer reads in blocks of 64 frames, and
/// one more with a sampling rate of its own, which sceAudioSRC*, sceAudioOutput2* and sceVaudio
/// share. Time passes with the host's clock, whether or not this computer plays the sound.
/// Behavior as recorded on hardware (pspautotests audio/sceaudio, output2 and blocking).
///
/// The functions return what the ones of sceAudio do: a result, or an error code.
class AudioMixer {
public:
    // The channels.
    uint32_t reserve(int32_t channel, int32_t samples, int32_t format);
    uint32_t release(int32_t channel);
    uint32_t set_length(int32_t channel, int32_t samples);
    uint32_t set_format(int32_t channel, int32_t format);
    uint32_t set_volume(int32_t channel, int32_t left, int32_t right);
    /// Plays a buffer. A blocking call waits while another one plays.
    uint32_t output(CpuContext* ctx, int32_t channel, int32_t left, int32_t right, uint32_t address, bool blocking);
    /// Plays a buffer on a channel that is not reserved.
    uint32_t output_once(CpuContext* ctx, int32_t channel, int32_t samples, int32_t format, int32_t left,
                         int32_t right, uint32_t address);
    /// Frames still to play. With `playing_only`, a finished null buffer does not count.
    uint32_t rest(int32_t channel, bool playing_only);

    // The channel with a sampling rate.
    uint32_t stream_reserve(uint32_t samples, uint32_t rate, uint32_t channels);
    uint32_t stream_release();
    uint32_t stream_set_length(int32_t samples);
    uint32_t stream_rest();
    uint32_t stream_output(CpuContext* ctx, int32_t volume, uint32_t address);
    /// Waits until nothing plays any more.
    void stream_drain(CpuContext* ctx);

    void set_sample_rate(uint32_t rate);
    void set_master_volume(uint32_t volume);
    void set_enabled(bool enabled);
    bool enabled();
    void set_observer(AudioPcmObserver observer);
    AudioOutputState state();
    void reset();

private:
    /// Stereo sound with the volume applied.
    struct Buffer {
        std::vector<int16_t> pcm;
        uint32_t position = 0;
        uint32_t frames() const { return static_cast<uint32_t>(pcm.size() / 2u); }
    };
    struct Channel {
        bool reserved = false;
        uint32_t samples = 0, format = 0;
        int32_t left = 0, right = 0;
        Buffer current, next;
        bool waiting = false; ///< a thread waits until `current` has been played
        uint32_t null_rest = 0; ///< what a null buffer leaves as the rest
        uint64_t finished = 0; ///< number of buffers played
        bool playing() const { return current.position < current.frames(); }
    };
    struct Stream {
        bool reserved = false;
        uint32_t samples = 0, rate = 44100;
        std::deque<uint64_t> ends; ///< when the buffers have been played, in nanoseconds
        uint64_t quiet = 0; ///< when the hardware is done with the last one
    };
    /// Sound on its way to the host's device.
    struct Queue {
        std::deque<int16_t> pcm;
        bool started = false;
        uint32_t frames() const { return static_cast<uint32_t>(pcm.size() / 2u); }
    };
    using Lock = std::unique_lock<std::mutex>;

    void advance();
    bool mix_block();
    void start_channel(Channel& channel, Buffer buffer);
    uint64_t block_time(uint64_t block) const;
    uint64_t finish_time(const Channel& channel) const;
    uint32_t read_buffer(CpuContext* ctx, const Channel& channel, uint32_t address, Buffer& buffer) const;
    uint32_t wait_channel(CpuContext* ctx, Lock& lock, Channel& channel);
    std::vector<int16_t> resample(const std::vector<int16_t>& input, int32_t volume) const;
    void open_device(Lock& lock);
    uint32_t fill_device(int16_t* pcm, uint32_t frames);
    uint32_t take_sound(int16_t* pcm, uint32_t frames, uint32_t speed);
    void queue_sound(Queue& queue, const int16_t* pcm, size_t frames, size_t limit);
    void notify(Lock& lock, const std::vector<int16_t>& pcm);

    std::mutex mutex_;
    std::array<Channel, kAudioChannelCount> channels_;
    Stream stream_;
    uint32_t sample_rate_ = 44100;
    uint32_t master_volume_ = 30;
    uint64_t frames_queued_ = 0, frames_played_ = 0;

    // The mixer runs while a channel has something to play, and one block longer.
    bool running_ = false;
    uint64_t start_ = 0, blocks_ = 0;

    bool enabled_ = false, device_failed_ = false;
    AudioPcmObserver observer_;
    Queue channel_queue_, stream_queue_;
    HostAudio device_; ///< last, so that its thread ends first
};

/// Makes sound longer or shorter, and with that deeper or higher, by drawing lines between the samples (stereo).
void stretch_sound(const std::vector<int16_t>& from, int16_t* to, uint32_t frames);

} // namespace anypsp::prx
