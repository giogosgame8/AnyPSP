#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace anypsp::prx {

/// Plays 16-bit stereo sound on this computer. Only Windows has a device so far.
class HostAudio {
public:
    /// Fills a buffer with up to `frames` stereo frames and returns how many it wrote. Called
    /// from a thread of its own, every few milliseconds.
    using Source = std::function<uint32_t(int16_t* pcm, uint32_t frames)>;

    HostAudio();
    ~HostAudio();
    HostAudio(const HostAudio&) = delete;
    HostAudio& operator=(const HostAudio&) = delete;

    /// Starts playing. False when there is no device.
    bool open(uint32_t sample_rate, Source source);
    void close();
    bool is_open() const { return device_ != nullptr; }

private:
    struct Device;
    std::unique_ptr<Device> device_;
};

} // namespace anypsp::prx
