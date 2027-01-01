#pragma once

#include "gpu/pixel_pipeline.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace anypsp::gpu {

struct TextureImage {
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> rgba; ///< not multiplied with alpha
};

/// Pictures that take the place of a program's textures, and the program's own ones for those who make such pictures.
/// They are PNG files with a name that comes from the texture's content. Reading and writing needs Windows.
class TextureFiles {
public:
    static constexpr uint32_t kMostTimes = 4;
    static constexpr size_t kMostSaved = 5000; ///< videos are textures too, with new content for every picture

    /// Knows all pictures in `folder` and the folders in it, except `folder`/saved, where it writes to with `save`.
    TextureFiles(const std::filesystem::path& folder, bool save);

    /// The picture with this name if it is 1, 2 or 4 times as large in both directions, or nullptr.
    std::shared_ptr<const MipLevel> find(const std::string& name, uint32_t width, uint32_t height);
    void save(const std::string& name, const MipLevel& texture);
    bool saves() const { return m_save; }

private:
    std::filesystem::path m_saved;
    std::map<std::string, std::filesystem::path> m_files; // without .png, in small letters
    bool m_save = false;
    size_t m_count = 0;
};

bool read_png(const std::filesystem::path& path, TextureImage& out);
bool read_png(std::span<const uint8_t> file, TextureImage& out);
bool write_png(const std::filesystem::path& path, const TextureImage& image);

} // namespace anypsp::gpu
