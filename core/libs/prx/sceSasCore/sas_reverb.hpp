#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace anypsp::prx {

/// The reverb of sceSasCore. It is the one of the PlayStation's sound chip, which psx-spx
/// documents with its presets. It works at half the sampling rate.
class SasReverb {
public:
    static constexpr int kTypes = 9;

    /// Chooses the effect: 0..8, or -1 for none.
    void set_type(int type);
    /// Length and strength of the echo, 0..127. Only the types echo and delay use them.
    void set_parameters(int delay, int feedback);

    /// Processes one stereo sample of the 22050 Hz the effect works at.
    std::array<int32_t, 2> process(int32_t left, int32_t right);

private:
    struct Settings {
        // Offsets in units of four samples, volumes with 0x8000 as 1.
        std::array<uint16_t, 32> value{};
    };
    void apply();
    int32_t& at(int32_t offset);

    int type_ = -1;
    int delay_ = 0, feedback_ = 0;
    Settings settings_;
    std::vector<int32_t> buffer_;
    size_t size_ = 0; ///< how much of the buffer the effect uses
    size_t position_ = 0;
};

} // namespace anypsp::prx
