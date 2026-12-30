#include "gpu/texture_check.hpp"

#include <algorithm>

namespace anypsp::gpu {

bool compare_texture(std::span<const uint32_t> found, const std::shared_ptr<const MipLevel>& original, uint32_t place,
                     TextureCheck& check) {
    ++check.compared;
    const auto& wanted = original->rgba;
    uint32_t wrong = 0;
    for (size_t i = 0; i < wanted.size(); ++i) wrong += i >= found.size() || found[i] != wanted[i] ? 1u : 0u;
    if (wrong == 0u) return false;
    check.damaged.push_back({place, wrong, original, {found.begin(), found.end()}});
    return true;
}

std::string texture_report(const TextureCheck& check) {
    constexpr size_t kBlock = 256, kMostBlocks = 128, kMostTextures = 50;
    if (check.compared == 0u) return "no textures on the graphics card\n";
    std::string text = std::to_string(check.compared) + " textures on the graphics card, ";
    if (check.damaged.empty()) return text + "none is damaged\n";
    text += std::to_string(check.damaged.size()) + " damaged\n";
    for (size_t n = 0; n < std::min(check.damaged.size(), kMostTextures); ++n) {
        const auto& texture = check.damaged[n];
        const auto& wanted = texture.original->rgba;
        text += "  " + std::to_string(n + 1u) + ": " + std::to_string(texture.original->width) + " x " +
                std::to_string(texture.original->height) + " at " + std::to_string(texture.place) + ", " +
                std::to_string(texture.texels) + " of " + std::to_string(wanted.size()) + " texels, blocks of 256: ";
        for (size_t start = 0; start < std::min(wanted.size(), kBlock * kMostBlocks); start += kBlock) {
            const size_t end = std::min(start + kBlock, wanted.size());
            bool same = end <= texture.found.size();
            for (size_t i = start; same && i < end; ++i) same = texture.found[i] == wanted[i];
            text += same ? '.' : '#';
        }
        text += wanted.size() > kBlock * kMostBlocks ? "...\n" : "\n";
    }
    return text;
}

} // namespace anypsp::gpu
