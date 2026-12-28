#include "libs/prx/sceSasCore/sas_reverb.hpp"

#include <algorithm>

namespace anypsp::prx {
namespace {

// Names and order of the sound chip's registers, as in psx-spx.
enum Register : size_t {
    dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL,
    vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2,
    dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4,
    dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN,
};

struct Preset {
    uint32_t bytes; // size of the work area
    std::array<uint16_t, 32> value;
};

constexpr int kEcho = 6, kDelay = 7;

// In the order of sceSasCore's types.
constexpr std::array<Preset, SasReverb::kTypes> kPresets{{
    // Room
    {0x26C0, {0x007D, 0x005B, 0x6D80, 0x54B8, 0xBED0, 0x0000, 0x0000, 0xBA80, 0x5800, 0x5300, 0x04D6,
              0x0333, 0x03F0, 0x0227, 0x0374, 0x01EF, 0x0334, 0x01B5, 0x0000, 0x0000, 0x0000, 0x0000,
              0x0000, 0x0000, 0x0000, 0x0000, 0x01B4, 0x0136, 0x00B8, 0x005C, 0x8000, 0x8000}},
    // Small studio
    {0x1F40, {0x0033, 0x0025, 0x70F0, 0x4FA8, 0xBCE0, 0x4410, 0xC0F0, 0x9C00, 0x5280, 0x4EC0, 0x03E4,
              0x031B, 0x03A4, 0x02AF, 0x0372, 0x0266, 0x031C, 0x025D, 0x025C, 0x018E, 0x022F, 0x0135,
              0x01D2, 0x00B7, 0x018F, 0x00B5, 0x00B4, 0x0080, 0x004C, 0x0026, 0x8000, 0x8000}},
    // Medium studio
    {0x4840, {0x00B1, 0x007F, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xB4C0, 0x5280, 0x4EC0, 0x0904,
              0x076B, 0x0824, 0x065F, 0x07A2, 0x0616, 0x076C, 0x05ED, 0x05EC, 0x042E, 0x050F, 0x0305,
              0x0462, 0x02B7, 0x042F, 0x0265, 0x0264, 0x01B2, 0x0100, 0x0080, 0x8000, 0x8000}},
    // Large studio
    {0x6FE0, {0x00E3, 0x00A9, 0x6F60, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xA680, 0x5680, 0x52C0, 0x0DFB,
              0x0B58, 0x0D09, 0x0A3C, 0x0BD9, 0x0973, 0x0B59, 0x08DA, 0x08D9, 0x05E9, 0x07EC, 0x04B0,
              0x06EF, 0x03D2, 0x05EA, 0x031D, 0x031C, 0x0238, 0x0154, 0x00AA, 0x8000, 0x8000}},
    // Hall
    {0xADE0, {0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, 0xB800, 0xBC00, 0xC000, 0x6000, 0x5C00, 0x15BA,
              0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1, 0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1,
              0x0A00, 0x06CD, 0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, 0x8000, 0x8000}},
    // Space echo
    {0xF6C0, {0x033D, 0x0231, 0x7E00, 0x5000, 0xB400, 0xB000, 0x4C00, 0xB000, 0x6000, 0x5400, 0x1ED6,
              0x1A31, 0x1D14, 0x183B, 0x1BC2, 0x16B2, 0x1A32, 0x15EF, 0x15EE, 0x1055, 0x1334, 0x0F2D,
              0x11F6, 0x0C5D, 0x1056, 0x0AE1, 0x0AE0, 0x07A2, 0x0464, 0x0232, 0x8000, 0x8000}},
    // Echo
    {0x18040, {0x0001, 0x0001, 0x7FFF, 0x7FFF, 0x0000, 0x0000, 0x0000, 0x8100, 0x0000, 0x0000, 0x1FFF,
               0x0FFF, 0x1005, 0x0005, 0x0000, 0x0000, 0x1005, 0x0005, 0x0000, 0x0000, 0x0000, 0x0000,
               0x0000, 0x0000, 0x0000, 0x0000, 0x1004, 0x1002, 0x0004, 0x0002, 0x8000, 0x8000}},
    // Delay
    {0x18040, {0x0001, 0x0001, 0x7FFF, 0x7FFF, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x1FFF,
               0x0FFF, 0x1005, 0x0005, 0x0000, 0x0000, 0x1005, 0x0005, 0x0000, 0x0000, 0x0000, 0x0000,
               0x0000, 0x0000, 0x0000, 0x0000, 0x1004, 0x1002, 0x0004, 0x0002, 0x8000, 0x8000}},
    // Pipe
    {0x3C00, {0x0017, 0x0013, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0x8500, 0x5F80, 0x54C0, 0x0371,
              0x02AF, 0x02E5, 0x01DF, 0x02B0, 0x01D7, 0x0358, 0x026A, 0x01D6, 0x011E, 0x012D, 0x00B1,
              0x011F, 0x0059, 0x01A0, 0x00E3, 0x0058, 0x0040, 0x0028, 0x0014, 0x8000, 0x8000}},
}};

int32_t saturate(int64_t value) { return static_cast<int32_t>(std::clamp<int64_t>(value, -0x8000, 0x7FFF)); }

} // namespace

void SasReverb::set_type(int type) {
    type_ = type;
    if (type >= 0) {
        // What is in the work area keeps sounding, as on the PSP.
        size_ = kPresets[static_cast<size_t>(type)].bytes / sizeof(int16_t);
        buffer_.resize(kPresets[kEcho].bytes / sizeof(int16_t));
        position_ %= size_;
    }
    apply();
}

void SasReverb::set_parameters(int delay, int feedback) {
    delay_ = delay;
    feedback_ = feedback;
    apply();
}

void SasReverb::apply() {
    if (type_ < 0) return;
    settings_.value = kPresets[static_cast<size_t>(type_)].value;
    if (type_ != kEcho && type_ != kDelay) return;
    // The presets are for the longest delay. A shorter one moves the points that are a whole or
    // half buffer away.
    const int length = 0x1000 * delay_ / 127;
    auto& v = settings_.value;
    v[mLSAME] = static_cast<uint16_t>(2 * length - 1);
    v[mRSAME] = static_cast<uint16_t>(length - 1);
    v[mLCOMB1] = v[dLSAME] = static_cast<uint16_t>(length + 5);
    v[mLAPF1] = static_cast<uint16_t>(length + 4);
    v[mRAPF1] = static_cast<uint16_t>(length + 2);
    if (type_ == kEcho) v[vWALL] = static_cast<uint16_t>(-0x7F00 * feedback_ / 127);
}

int32_t& SasReverb::at(int32_t offset) {
    const auto size = static_cast<int64_t>(size_);
    return buffer_[static_cast<size_t>(((static_cast<int64_t>(position_) + offset) % size + size) % size)];
}

std::array<int32_t, 2> SasReverb::process(int32_t left, int32_t right) {
    if (type_ < 0) return {0, 0};
    const auto volume = [&](Register r) { return int64_t{static_cast<int16_t>(settings_.value[r])}; };
    const auto offset = [&](Register r) { return int32_t{static_cast<int16_t>(settings_.value[r])} * 4; };

    const int64_t in_left = volume(vLIN) * saturate(left) >> 15, in_right = volume(vRIN) * saturate(right) >> 15;
    const auto reflect = [&](Register target, Register source, int64_t input) {
        const int64_t before = at(offset(target) - 1);
        const int64_t wall = at(offset(source)) * volume(vWALL) >> 15;
        at(offset(target)) = saturate(((input + wall - before) * volume(vIIR) >> 15) + before);
    };
    reflect(mLSAME, dLSAME, in_left);
    reflect(mRSAME, dRSAME, in_right);
    reflect(mLDIFF, dRDIFF, in_left);
    reflect(mRDIFF, dLDIFF, in_right);

    const auto echo = [&](Register a, Register b, Register c, Register d) {
        return (volume(vCOMB1) * at(offset(a)) + volume(vCOMB2) * at(offset(b)) + volume(vCOMB3) * at(offset(c)) +
                volume(vCOMB4) * at(offset(d))) >> 15;
    };
    const auto all_pass = [&](int64_t input, Register target, Register distance, Register gain) {
        const int64_t before = at(offset(target) - offset(distance));
        const int64_t stored = saturate(input - (volume(gain) * before >> 15));
        at(offset(target)) = static_cast<int32_t>(stored);
        return (stored * volume(gain) >> 15) + before;
    };
    int64_t out_left = echo(mLCOMB1, mLCOMB2, mLCOMB3, mLCOMB4);
    int64_t out_right = echo(mRCOMB1, mRCOMB2, mRCOMB3, mRCOMB4);
    out_left = all_pass(all_pass(out_left, mLAPF1, dAPF1, vAPF1), mLAPF2, dAPF2, vAPF2);
    out_right = all_pass(all_pass(out_right, mRAPF1, dAPF1, vAPF1), mRAPF2, dAPF2, vAPF2);

    position_ = (position_ + 1u) % size_;
    return {saturate(out_left), saturate(out_right)};
}

} // namespace anypsp::prx
