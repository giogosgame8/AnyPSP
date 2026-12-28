#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace anypsp::loader {

/// Reads the files of a game disc from an ISO 9660 image, plain (.iso) or compressed (.cso).
class DiscImage {
public:
    static constexpr uint32_t kSectorSize = 2048;

    struct Entry {
        std::string name;
        uint32_t sector = 0;
        uint32_t size = 0;
        bool is_directory = false;
        std::array<uint8_t, 7> recorded{}; // year - 1900, month, day, hour, minute, second, zone
    };

    /// Throws std::runtime_error when the file is not a readable disc image.
    explicit DiscImage(const std::filesystem::path& path);

    uint32_t sector_count() const { return static_cast<uint32_t>(size_ / kSectorSize); }
    uint64_t size() const { return size_; }

    /// Reads bytes of the disc. Returns how many there were before its end.
    size_t read(uint64_t offset, uint8_t* out, size_t size);

    /// Finds a file or directory by its path below the root, without regard to case.
    std::optional<Entry> find(const std::string& path);

    /// The entries of a directory, without the ones for itself and its parent.
    const std::vector<Entry>& list(const Entry& directory);

private:
    void read_block(uint32_t index, std::vector<uint8_t>& out);
    void read_file(uint64_t offset, uint8_t* out, size_t size);

    std::ifstream file_;
    uint64_t size_ = 0;
    uint64_t file_size_ = 0;
    // Compressed images: where each block starts in the file.
    std::vector<uint32_t> index_;
    uint32_t block_size_ = 0;
    uint32_t index_shift_ = 0;
    uint32_t cached_block_ = UINT32_MAX;
    std::vector<uint8_t> cache_;
    Entry root_;
    std::map<uint32_t, std::vector<Entry>> directories_; // by sector
};

} // namespace anypsp::loader
