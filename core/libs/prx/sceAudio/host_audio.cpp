#include "libs/prx/sceAudio/host_audio.hpp"

#include "runtime/host_settings.hpp"

#include <utility>

#ifdef _WIN32
#include <array>
#include <atomic>
#include <chrono>
#include <thread>

#include <windows.h>
#include <mmsystem.h>
#endif

namespace anypsp::prx {

#ifdef _WIN32

struct HostAudio::Device {
    static constexpr uint32_t kFrames = 512; // 12 ms
    struct Buffer {
        WAVEHDR header{};
        std::array<int16_t, kFrames * 2> pcm{};
        bool playing = false;
    };

    HWAVEOUT handle = nullptr;
    Source source;
    std::array<Buffer, 4> buffers;
    std::atomic<bool> stop{false};
    std::thread feeder;

    void retire(Buffer& buffer) {
        waveOutUnprepareHeader(handle, &buffer.header, sizeof(WAVEHDR));
        buffer.playing = false;
    }

    void feed() {
        while (!stop.load()) {
            for (auto& buffer : buffers) {
                if (buffer.playing && (buffer.header.dwFlags & WHDR_DONE) != 0) retire(buffer);
                if (buffer.playing) continue;
                const uint32_t frames = source(buffer.pcm.data(), kFrames);
                if (frames == 0u) break;
                // Loudness grows faster than the numbers, so the square gives even steps.
                const auto volume = static_cast<int32_t>(host_volume());
                for (uint32_t i = 0; volume < 100 && i < frames * 2u; ++i) {
                    buffer.pcm[i] = static_cast<int16_t>(buffer.pcm[i] * (volume * volume) / 10000);
                }
                buffer.header = {};
                buffer.header.lpData = reinterpret_cast<LPSTR>(buffer.pcm.data());
                buffer.header.dwBufferLength = frames * 2u * static_cast<DWORD>(sizeof(int16_t));
                if (waveOutPrepareHeader(handle, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) continue;
                buffer.playing = true;
                if (waveOutWrite(handle, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) retire(buffer);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    ~Device() {
        stop.store(true);
        if (feeder.joinable()) feeder.join();
        waveOutReset(handle);
        for (auto& buffer : buffers)
            if (buffer.playing) retire(buffer);
        waveOutClose(handle);
    }
};

bool HostAudio::open(uint32_t sample_rate, Source source) {
    close();
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = sample_rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 4;
    format.nAvgBytesPerSec = sample_rate * 4u;
    HWAVEOUT handle = nullptr;
    if (waveOutOpen(&handle, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !handle) return false;
    device_ = std::make_unique<Device>();
    device_->handle = handle;
    device_->source = std::move(source);
    device_->feeder = std::thread([device = device_.get()] { device->feed(); });
    return true;
}

#else

struct HostAudio::Device {};
bool HostAudio::open(uint32_t, Source) { return false; }

#endif

HostAudio::HostAudio() = default;
HostAudio::~HostAudio() = default;
void HostAudio::close() { device_.reset(); }

} // namespace anypsp::prx
