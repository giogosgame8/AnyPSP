#pragma once

#include "gpu/pixel_pipeline.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace anypsp::gpu {

struct TextureImage {
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> rgba; ///< not multiplied with alpha
};

/// Pictures that take the place of a program's textures, and the program's own ones for those who make such pictures.
/// They are PNG, JPEG or DDS files with a name that comes from the texture's content. Reading and writing needs Windows.
/// Threads of their own read the files, so that drawing does not have to wait.
class TextureFiles {
public:
    static constexpr uint32_t kMostTimes = 4;
    static constexpr size_t kMostSaved = 5000; ///< videos are textures too, with new content for every picture

    /// Knows all pictures in `folder` and the folders in it, except `folder`/saved, where it writes to with `save`.
    TextureFiles(const std::filesystem::path& folder, bool save);
    ~TextureFiles();
    TextureFiles(const TextureFiles&) = delete;
    TextureFiles& operator=(const TextureFiles&) = delete;

    /// A file that is being read. Nobody reads it any more when the last one who asked for it is gone.
    struct Picture {
        std::string name;
        std::filesystem::path path;
        uint32_t width = 0, height = 0; ///< of the texture that it replaces
        std::shared_ptr<const MipLevel> mip; ///< once it is done. Stays empty if the file cannot be used
        std::atomic<bool> done = false;
    };
    /// Starts to read the picture with this name, which has to be 1, 2 or 4 times as large in both directions. nullptr: there is none.
    std::shared_ptr<const Picture> find(const std::string& name, uint32_t width, uint32_t height);
    /// Waits until everything that was asked for is read.
    void wait();
    void save(const std::string& name, const MipLevel& texture);
    bool saves() const { return m_save; }
    bool empty() const { return m_files.empty(); }

private:
    void read_files();

    std::filesystem::path m_saved;
    std::map<std::string, std::filesystem::path> m_files; // without .png, in small letters
    std::mutex m_mutex; // for the next four
    std::condition_variable m_news;
    std::deque<std::weak_ptr<Picture>> m_waiting;
    size_t m_in_work = 0;
    bool m_stop = false;
    std::vector<std::thread> m_readers;
    bool m_save = false;
    size_t m_count = 0;
};

/// Any picture that Windows can read, among them PNG, JPEG, and DDS with BC1, BC2 or BC3.
bool read_picture(const std::filesystem::path& path, TextureImage& out);
bool read_png(std::span<const uint8_t> file, TextureImage& out);
bool write_png(const std::filesystem::path& path, const TextureImage& image);

} // namespace anypsp::gpu
