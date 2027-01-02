#include "libs/prx/sceAudio/audio_mixer.hpp"

#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace anypsp::prx {
namespace {

constexpr uint32_t kNotInitialized = 0x80260001u;
constexpr uint32_t kBusy = 0x80260002u;
constexpr uint32_t kBadChannel = 0x80260003u;
constexpr uint32_t kNoChannel = 0x80260005u;
constexpr uint32_t kBadSize = 0x80260006u;
constexpr uint32_t kBadFormat = 0x80260007u;
constexpr uint32_t kNotReserved = 0x80260008u;
constexpr uint32_t kBadRate = 0x8026000Au;
constexpr uint32_t kBadVolume = 0x8026000Bu;
constexpr uint32_t kStreamBusy = 0x80268002u;
constexpr uint32_t kUnsupported = 0x80000003u;
constexpr uint32_t kInvalidSize = 0x80000104u;
constexpr uint32_t kBadAddress = 0x800200D3u;

constexpr uint32_t kBlockFrames = 64;
constexpr uint32_t kMaxSamples = 0xFFC0;
constexpr int32_t kMaxVolume = 0xFFFF, kMaxStreamVolume = 0xFFFFF;
constexpr int32_t kStereo = 0, kMono = 0x10;
constexpr uint32_t kMinStreamSamples = 17, kMaxStreamSamples = 4111;
constexpr uint64_t kStartMicroseconds = 110; // starting the hardware keeps the CPU this long
constexpr uint64_t kQuietNanoseconds = 700'000;

// Sound for the device waits until there is this much, so that it does not stop in between.
constexpr uint32_t kQueueStart = 1024, kQueueLimit = 6144;

uint64_t now_ns() { return host_now_us() * 1000u; }

bool valid_length(int32_t samples) {
    return samples > 0 && static_cast<uint32_t>(samples) <= kMaxSamples && samples % 64 == 0;
}
bool valid_format(int32_t format) { return format == kStereo || format == kMono; }

int16_t saturate(int64_t value) { return static_cast<int16_t>(std::clamp<int64_t>(value, -32768, 32767)); }

/// Blocks the calling thread. Outside a running program, this one.
void wait_until(CpuContext* ctx, uint64_t microseconds) {
    if (guest_runtime_active()) guest_wait_until(ctx, microseconds);
    else host_sleep_until_us(microseconds);
}

} // namespace

// ---- time ----

uint64_t AudioMixer::block_time(uint64_t block) const {
    return start_ + block * kBlockFrames * 1'000'000'000u / sample_rate_;
}

/// Mixes the next block. False when no channel plays.
bool AudioMixer::mix_block() {
    std::array<int32_t, kBlockFrames * 2> sum{};
    bool any = false;
    for (auto& channel : channels_) {
        if (!channel.playing()) continue;
        any = true;
        auto& buffer = channel.current;
        const uint32_t frames = std::min(kBlockFrames, buffer.frames() - buffer.position);
        for (uint32_t i = 0; i < frames * 2u; ++i) sum[i] += buffer.pcm[size_t{buffer.position} * 2u + i];
        buffer.position += frames;
        frames_played_ += frames;
        if (channel.playing()) continue;
        ++channel.finished;
        channel.current = std::exchange(channel.next, {});
        channel.waiting = false;
    }
    if (any && device_.is_open()) {
        std::array<int16_t, kBlockFrames * 2> pcm;
        std::transform(sum.begin(), sum.end(), pcm.begin(), saturate);
        queue_sound(channel_queue_, pcm.data(), kBlockFrames, kQueueLimit);
    }
    return any;
}

/// Does what the hardware did since the last call.
void AudioMixer::advance() {
    const uint64_t now = now_ns();
    while (running_ && block_time(blocks_) <= now) {
        ++blocks_;
        running_ = mix_block();
    }
    while (!stream_.ends.empty() && stream_.ends.front() <= now) stream_.ends.pop_front();
}

void AudioMixer::start_channel(Channel& channel, Buffer buffer) {
    channel.current = std::move(buffer);
    channel.null_rest = 0;
    if (running_) return;
    // An idle mixer takes the first block at once.
    running_ = true;
    start_ = now_ns();
    blocks_ = 1;
    mix_block();
}

/// When the mixer takes the last block of what the channel plays, in microseconds.
uint64_t AudioMixer::finish_time(const Channel& channel) const {
    const uint32_t left = channel.current.frames() - channel.current.position;
    return block_time(blocks_ + (left + kBlockFrames - 1u) / kBlockFrames - 1u) / 1000u + 1u;
}

// ---- channels ----

uint32_t AudioMixer::reserve(int32_t channel, int32_t samples, int32_t format) {
    Lock lock(mutex_);
    advance();
    if (channel >= kAudioChannelCount) return kBadChannel;
    if (channel < 0) {
        for (channel = kAudioChannelCount - 1; channel >= 0; --channel)
            if (!channels_[channel].reserved && !channels_[channel].playing()) break;
        if (channel < 0) return kNoChannel;
    }
    auto& c = channels_[channel];
    if (c.reserved) return kBadChannel;
    if (!valid_length(samples)) return kBadSize;
    if (!valid_format(format)) return kBadFormat;
    c.reserved = true;
    c.samples = static_cast<uint32_t>(samples);
    c.format = static_cast<uint32_t>(format);
    c.left = c.right = 0;
    open_device(lock);
    return static_cast<uint32_t>(channel);
}

uint32_t AudioMixer::release(int32_t channel) {
    if (channel < 0 || channel >= kAudioChannelCount) return kBadChannel;
    Lock lock(mutex_);
    advance();
    auto& c = channels_[channel];
    if (!c.reserved) return kNotReserved;
    if (c.waiting) return kBusy;
    // What it plays goes on to its end.
    c.reserved = false;
    c.null_rest = 0;
    return 0;
}

uint32_t AudioMixer::set_length(int32_t channel, int32_t samples) {
    if (channel < 0 || channel >= kAudioChannelCount) return kBadChannel;
    if (!valid_length(samples)) return kBadSize;
    Lock lock(mutex_);
    advance();
    auto& c = channels_[channel];
    if (!c.reserved) return kNotInitialized;
    if (c.waiting) return kBusy;
    c.samples = static_cast<uint32_t>(samples);
    return 0;
}

uint32_t AudioMixer::set_format(int32_t channel, int32_t format) {
    if (channel < 0 || channel >= kAudioChannelCount) return kBadChannel;
    if (!valid_format(format)) return kBadFormat;
    Lock lock(mutex_);
    advance();
    auto& c = channels_[channel];
    if (!c.reserved) return kNotReserved;
    if (c.playing()) return kBusy;
    c.format = static_cast<uint32_t>(format);
    return 0;
}

uint32_t AudioMixer::set_volume(int32_t channel, int32_t left, int32_t right) {
    if (left > kMaxVolume || right > kMaxVolume) return kBadVolume;
    if (channel < 0 || channel >= kAudioChannelCount) return kBadChannel;
    Lock lock(mutex_);
    // A negative volume leaves that side as it is.
    if (left >= 0) channels_[channel].left = left;
    if (right >= 0) channels_[channel].right = right;
    return 0;
}

uint32_t AudioMixer::rest(int32_t channel, bool playing_only) {
    if (channel < 0 || channel >= kAudioChannelCount) return kBadChannel;
    Lock lock(mutex_);
    advance();
    const auto& c = channels_[channel];
    if (!c.playing()) return playing_only ? 0u : c.null_rest;
    return c.current.frames() - c.current.position + (c.waiting ? c.samples : 0u);
}

/// Reads the program's samples and applies the volumes.
uint32_t AudioMixer::read_buffer(CpuContext* ctx, const Channel& channel, uint32_t address, Buffer& buffer) const {
    const size_t inputs = channel.format == static_cast<uint32_t>(kMono) ? 1u : 2u;
    std::vector<int16_t> input(channel.samples * inputs);
    try {
        ctx->mem->read_block(address, input.data(), input.size() * sizeof(int16_t));
    } catch (const MemoryAccessError&) {
        return kBadAddress;
    }
    const int64_t left = int64_t{channel.left} * master_volume_ / 30, right = int64_t{channel.right} * master_volume_ / 30;
    buffer.pcm.resize(size_t{channel.samples} * 2u);
    for (size_t i = 0; i < channel.samples; ++i) {
        buffer.pcm[2u * i] = saturate(input[i * inputs] * left >> 15);
        buffer.pcm[2u * i + 1u] = saturate(input[i * inputs + inputs - 1u] * right >> 15);
    }
    return 0;
}

/// Waits until the buffer that plays now is finished.
uint32_t AudioMixer::wait_channel(CpuContext* ctx, Lock& lock, Channel& channel) {
    channel.waiting = true;
    const uint64_t target = channel.finished + 1u;
    while (channel.waiting && channel.finished < target) {
        const uint64_t until = finish_time(channel);
        lock.unlock();
        wait_until(ctx, until);
        lock.lock();
        advance();
    }
    return channel.reserved ? 0u : kNotInitialized;
}

uint32_t AudioMixer::output(CpuContext* ctx, int32_t channel, int32_t left, int32_t right, uint32_t address,
                            bool blocking) {
    if (channel < 0 || channel >= kAudioChannelCount) return kBadChannel;
    if (left > kMaxVolume || right > kMaxVolume) return kBadVolume;
    Lock lock(mutex_);
    advance();
    auto& c = channels_[channel];
    if (!c.reserved) return kNotInitialized;
    if (c.playing() && (!blocking || c.waiting)) return kBusy;
    if (c.playing() && guest_runtime_active())
        if (const uint32_t error = guest_wait_error()) return error;
    if (left >= 0) c.left = left;
    if (right >= 0) c.right = right;
    const uint32_t samples = c.samples;

    if (address == 0u) {
        // Nothing to play: only waits.
        if (c.playing())
            if (const uint32_t error = wait_channel(ctx, lock, c)) return error;
        c.null_rest = samples;
        return samples;
    }
    Buffer buffer;
    if (const uint32_t error = read_buffer(ctx, c, address, buffer)) return error;
    open_device(lock);
    frames_queued_ += samples;
    const std::vector<int16_t> heard = observer_ ? buffer.pcm : std::vector<int16_t>{};
    if (c.playing()) {
        // Goes on without a gap when the one before is finished.
        c.next = std::move(buffer);
        c.null_rest = 0;
        if (const uint32_t error = wait_channel(ctx, lock, c)) return error;
    } else {
        const uint64_t begin = host_now_us();
        const bool idle = !running_;
        start_channel(c, std::move(buffer));
        if (idle) host_sleep_until_us(begin + kStartMicroseconds);
    }
    notify(lock, heard);
    return samples;
}

uint32_t AudioMixer::output_once(CpuContext* ctx, int32_t channel, int32_t samples, int32_t format, int32_t left,
                                 int32_t right, uint32_t address) {
    if (channel >= kAudioChannelCount) return kBadChannel;
    if (samples <= 0) return kBadSize;
    if (!valid_format(format)) return kBadFormat;
    if (left < 0 || right < 0 || left > kMaxVolume || right > kMaxVolume) return kBadVolume;
    Lock lock(mutex_);
    advance();
    if (channel < 0) {
        for (channel = kAudioChannelCount - 1; channel >= 0; --channel)
            if (!channels_[channel].reserved && !channels_[channel].playing()) break;
        if (channel < 0) return kNoChannel;
    }
    auto& c = channels_[channel];
    if (c.reserved) return kBadChannel;
    if (address == 0u) return static_cast<uint32_t>(channel);
    Channel once;
    once.samples = static_cast<uint32_t>(samples);
    once.format = static_cast<uint32_t>(format);
    once.left = left;
    once.right = right;
    Buffer buffer;
    if (const uint32_t error = read_buffer(ctx, once, address, buffer)) return error;
    open_device(lock);
    frames_queued_ += once.samples;
    const std::vector<int16_t> heard = observer_ ? buffer.pcm : std::vector<int16_t>{};
    start_channel(c, std::move(buffer));
    notify(lock, heard);
    return static_cast<uint32_t>(channel);
}

// ---- the channel with a sampling rate ----

uint32_t AudioMixer::stream_reserve(uint32_t samples, uint32_t rate, uint32_t channels) {
    samples &= 0x7FFFFFFFu; // the highest bit is not looked at
    if (samples < kMinStreamSamples || samples > kMaxStreamSamples) return kInvalidSize;
    if (channels != 2u) return channels == 4u ? kUnsupported : kInvalidSize;
    static constexpr std::array<uint32_t, 10> kRates{0,     8000,  11025, 12000, 16000,
                                                     22050, 24000, 32000, 44100, 48000};
    if (std::find(kRates.begin(), kRates.end(), rate) == kRates.end()) return kBadRate;
    Lock lock(mutex_);
    advance();
    if (stream_.reserved) return kStreamBusy;
    stream_.reserved = true;
    stream_.samples = samples;
    stream_.rate = rate != 0u ? rate : 44100u;
    open_device(lock);
    return 0;
}

uint32_t AudioMixer::stream_release() {
    Lock lock(mutex_);
    advance();
    if (!stream_.reserved) return kNotReserved;
    if (!stream_.ends.empty()) return kStreamBusy;
    stream_ = {};
    return 0;
}

uint32_t AudioMixer::stream_set_length(int32_t samples) {
    if (samples < static_cast<int32_t>(kMinStreamSamples) || samples > static_cast<int32_t>(kMaxStreamSamples))
        return kBadSize;
    Lock lock(mutex_);
    if (!stream_.reserved) return kNotReserved;
    stream_.samples = static_cast<uint32_t>(samples);
    return 0;
}

uint32_t AudioMixer::stream_rest() {
    Lock lock(mutex_);
    advance();
    // Whole buffers, in the length that is set now.
    return stream_.reserved ? static_cast<uint32_t>(stream_.ends.size()) * stream_.samples : kNotReserved;
}

void AudioMixer::stream_drain(CpuContext* ctx) {
    Lock lock(mutex_);
    advance();
    if (guest_runtime_active() && guest_wait_error() != 0u) return;
    const uint64_t until = stream_.ends.empty() ? stream_.quiet : stream_.ends.back();
    if (until <= now_ns()) return;
    lock.unlock();
    wait_until(ctx, until / 1000u + 1u);
}

uint32_t AudioMixer::stream_output(CpuContext* ctx, int32_t volume, uint32_t address) {
    if (volume < 0 || volume > kMaxStreamVolume) return kBadVolume;
    Lock lock(mutex_);
    advance();
    if (!stream_.reserved) return kNotReserved;
    if (address == 0u) {
        lock.unlock();
        stream_drain(ctx);
        return 0;
    }
    if (stream_.ends.size() >= 2u) return kBusy;

    const uint32_t samples = stream_.samples;
    std::vector<int16_t> input(size_t{samples} * 2u);
    try {
        ctx->mem->read_block(address, input.data(), input.size() * sizeof(int16_t));
    } catch (const MemoryAccessError&) {
        return kBadAddress;
    }
    const auto pcm = resample(input, volume);
    open_device(lock);
    if (device_.is_open())
        queue_sound(stream_queue_, pcm.data(), pcm.size() / 2u, size_t{2} * pcm.size() / 2u + kQueueLimit);
    frames_queued_ += pcm.size() / 2u;
    frames_played_ += pcm.size() / 2u;

    const uint64_t begin = now_ns();
    const bool idle = stream_.ends.empty();
    // The first sound comes a little after the call has begun to start the hardware.
    const uint64_t first_end = idle ? begin + 50'000u : stream_.ends.front();
    const uint64_t end = first_end + uint64_t{samples} * 1'000'000'000u / stream_.rate;
    stream_.ends.push_back(end);
    stream_.quiet = end + kQuietNanoseconds;
    notify(lock, pcm);
    // The sound is on its way, only the wait fails (intr/waits of pspautotests).
    if (guest_runtime_active())
        if (const uint32_t error = guest_wait_error()) return error;
    if (idle) host_sleep_until_us(begin / 1000u + kStartMicroseconds);
    else wait_until(ctx, first_end / 1000u + 1u);
    return samples;
}

/// Converts to the rate of the output, with linear interpolation.
std::vector<int16_t> AudioMixer::resample(const std::vector<int16_t>& input, int32_t volume) const {
    const auto count = static_cast<uint32_t>(input.size() / 2u);
    const uint32_t frames = (count * sample_rate_ + stream_.rate / 2u) / stream_.rate;
    const int64_t gain = int64_t{volume} * master_volume_ / 30;
    std::vector<int16_t> pcm(size_t{frames} * 2u);
    for (uint32_t i = 0; i < frames; ++i) {
        const uint64_t position = uint64_t{i} * stream_.rate;
        const uint32_t a = std::min(static_cast<uint32_t>(position / sample_rate_), count - 1u);
        const uint32_t b = std::min(a + 1u, count - 1u);
        const auto part = static_cast<int64_t>(position % sample_rate_);
        for (uint32_t side = 0; side < 2u; ++side) {
            const int64_t value = (input[2u * a + side] * (sample_rate_ - part) + input[2u * b + side] * part) / sample_rate_;
            pcm[2u * i + side] = saturate(value * gain >> 15);
        }
    }
    return pcm;
}

// ---- the host's device ----

void AudioMixer::queue_sound(Queue& queue, const int16_t* pcm, size_t frames, size_t limit) {
    // The two clocks differ a little. Without a limit the sound would get later and later.
    if (queue.frames() + frames > limit * std::max(host_clock_speed(), 100u) / 100u) return;
    queue.pcm.insert(queue.pcm.end(), pcm, pcm + frames * 2u);
}

void stretch_sound(const std::vector<int16_t>& from, int16_t* to, uint32_t frames) {
    const auto have = static_cast<uint32_t>(from.size() / 2u);
    for (uint32_t i = 0; i < frames; ++i) {
        const uint64_t place = (uint64_t{i} << 16u) * have / frames; // 16 bits behind the point
        const auto at = static_cast<uint32_t>(place >> 16u), next = std::min(at + 1u, have - 1u);
        const auto part = static_cast<int32_t>(place & 0xFFFFu) >> 1u;
        for (uint32_t side = 0; side < 2u; ++side) {
            const int32_t a = from[size_t{at} * 2u + side], b = from[size_t{next} * 2u + side];
            to[size_t{i} * 2u + side] = static_cast<int16_t>(a + (b - a) * part / 0x8000);
        }
    }
}

uint32_t AudioMixer::fill_device(int16_t* pcm, uint32_t frames) {
    const uint32_t speed = host_clock_speed();
    if (speed == 100u) return take_sound(pcm, frames, speed);
    std::vector<int16_t> played(size_t{std::max(frames * speed / 100u, 1u)} * 2u);
    const uint32_t taken = take_sound(played.data(), static_cast<uint32_t>(played.size() / 2u), speed);
    if (taken == 0u) return 0;
    played.resize(size_t{taken} * 2u);
    const uint32_t filled = std::clamp(taken * 100u / speed, 1u, frames);
    stretch_sound(played, pcm, filled);
    return filled;
}

uint32_t AudioMixer::take_sound(int16_t* pcm, uint32_t frames, uint32_t speed) {
    Lock lock(mutex_);
    advance();
    uint32_t filled = 0;
    std::vector<int32_t> sum(size_t{frames} * 2u);
    for (auto* queue : {&channel_queue_, &stream_queue_}) {
        const uint32_t ready = queue->frames();
        const bool more = queue == &channel_queue_ ? running_ : !stream_.ends.empty();
        if (ready == 0u) queue->started = false;
        else if (ready >= kQueueStart * speed / 100u || !more) queue->started = true;
        if (!queue->started) continue;
        const uint32_t count = std::min(frames, ready);
        for (uint32_t i = 0; i < count * 2u; ++i) sum[i] += queue->pcm[i];
        queue->pcm.erase(queue->pcm.begin(), queue->pcm.begin() + count * 2u);
        filled = std::max(filled, count);
    }
    for (uint32_t i = 0; i < filled * 2u; ++i) pcm[i] = saturate(sum[i]);
    return filled;
}

void AudioMixer::open_device(Lock& lock) {
    if (!enabled_ || device_failed_ || device_.is_open()) return;
    // Its thread takes the lock.
    const uint32_t rate = sample_rate_;
    lock.unlock();
    const bool opened = device_.open(rate, [this](int16_t* pcm, uint32_t frames) { return fill_device(pcm, frames); });
    lock.lock();
    device_failed_ = !opened;
}

void AudioMixer::notify(Lock& lock, const std::vector<int16_t>& pcm) {
    const auto observer = observer_;
    lock.unlock();
    if (observer) observer(pcm.data(), pcm.size() / 2u);
}

void AudioMixer::set_enabled(bool enabled) {
    {
        Lock lock(mutex_);
        if (enabled_ == enabled) return;
        enabled_ = enabled;
        device_failed_ = false;
    }
    // When enabling, the device opens with the next sound.
    if (!enabled) device_.close();
}

bool AudioMixer::enabled() {
    Lock lock(mutex_);
    return enabled_;
}

void AudioMixer::set_observer(AudioPcmObserver observer) {
    Lock lock(mutex_);
    observer_ = std::move(observer);
}

void AudioMixer::set_master_volume(uint32_t volume) {
    Lock lock(mutex_);
    master_volume_ = volume;
}

void AudioMixer::set_sample_rate(uint32_t rate) {
    device_.close();
    Lock lock(mutex_);
    advance();
    channel_queue_ = stream_queue_ = {};
    // Blocks that were mixed keep their time.
    start_ = block_time(blocks_);
    blocks_ = 0;
    sample_rate_ = rate;
}

AudioOutputState AudioMixer::state() {
    Lock lock(mutex_);
    advance();
    AudioOutputState state;
    state.output_enabled = enabled_;
    state.device_active = device_.is_open();
    state.sample_rate = sample_rate_;
    state.frames_queued_total = frames_queued_;
    state.frames_played_total = frames_played_;
    for (size_t i = 0; i < channels_.size(); ++i) {
        const auto& c = channels_[i];
        const uint32_t rest = c.current.frames() - c.current.position + c.next.frames();
        state.channels[i] = {c.reserved, c.samples, c.format, rest};
        state.queued_frames += rest;
    }
    return state;
}

void AudioMixer::reset() {
    device_.close();
    Lock lock(mutex_);
    channels_.fill({});
    stream_ = {};
    channel_queue_ = stream_queue_ = {};
    sample_rate_ = 44100;
    running_ = false;
    frames_queued_ = frames_played_ = 0;
    device_failed_ = false;
}

} // namespace anypsp::prx
