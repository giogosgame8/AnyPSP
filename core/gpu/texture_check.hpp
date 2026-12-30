#pragma once

#include "gpu/pixel_pipeline.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace anypsp::gpu {

/// What came out of comparing the textures on the graphics card with those that the CPU has sent there.
struct TextureCheck {
    struct Damaged {
        uint32_t place = 0; ///< in the texture memory of the card, in texels
        uint32_t texels = 0; ///< that are wrong
        std::shared_ptr<const MipLevel> original;
        std::vector<uint32_t> found;
    };
    uint32_t compared = 0;
    std::vector<Damaged> damaged;
};

/// Compares one texture and adds the result to `check`. True when it is damaged.
bool compare_texture(std::span<const uint32_t> found, const std::shared_ptr<const MipLevel>& original, uint32_t place,
                     TextureCheck& check);

/// The result for people, in lines.
std::string texture_report(const TextureCheck& check);

} // namespace anypsp::gpu
