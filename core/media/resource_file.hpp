#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anypsp::media {

/// Unpacks a stream of the PSP's "RLZ" compression. Empty when it is damaged or longer than `most` bytes.
std::vector<uint8_t> unpack_rlz(std::span<const uint8_t> packed, size_t most);

/// Reads the resource files of the PSP's system software (`PRF`, .rco): pictures, words and the places of both.
/// They are not encrypted. Only for the user's own copy: nothing of them is part of this project.
class ResourceFile {
public:
    struct Picture {
        uint32_t width = 0, height = 0;
        std::vector<uint32_t> pixels; ///< R8G8B8A8
    };
    enum class Kind { Plane, Button, Text };
    /// Something on a page. Places are in pixels from the middle of the screen, y goes up.
    struct Element {
        Kind kind = Kind::Plane;
        std::string name;
        float x = 0, y = 0, width = 0, height = 0; ///< no size: that of the picture
        uint32_t anchor = 0;       ///< what is at x, y: 1 the left and 2 the right side, 0x10 the top and 0x20 the bottom
        std::string picture;
        std::string start;         ///< what the PSP's program calls when it appears, for example "native:/SI"
        bool keeps_edges = false;  ///< only the middle of the picture is stretched
        size_t text = SIZE_MAX;    ///< number of the text
        float text_size = 0;       ///< in points
    };

    /// Returns null when the data is no such file or uses something unknown.
    static std::unique_ptr<ResourceFile> open(std::vector<uint8_t> file);

    /// Null when there is none.
    const Picture* picture(std::string_view name) const;
    /// All elements of a page in the order of drawing.
    std::vector<Element> page(std::string_view name) const;
    /// Languages are numbered as in the system settings. Empty when there is none.
    std::u16string text(uint32_t language, size_t number) const;

private:
    struct Entry {
        uint32_t kind = 0, name = 0, head = 0, count = 0, next = 0;
    };
    bool load(std::vector<uint8_t> file);
    template <class T> bool read(const std::vector<uint8_t>& from, size_t at, T& value) const;
    bool entry(size_t at, Entry& entry) const;
    std::string name_at(uint32_t offset) const { return string_at(m_names, offset); }
    std::string string_at(uint32_t table, uint32_t offset) const;
    template <class Use> void each(size_t table, const Use& use) const;
    void add_elements(size_t at, float x, float y, int depth, std::vector<Element>& elements) const;

    std::vector<uint8_t> m_file, m_index; ///< the index starts with the header, so its places are those in the file
    uint32_t m_pictures = 0, m_objects = 0, m_names = 0, m_actions = 0, m_picture_data = 0;
    std::map<std::string, uint32_t, std::less<>> m_picture_places;
    std::map<uint32_t, std::string> m_picture_names;
    std::map<uint32_t, std::vector<std::u16string>> m_texts;
    mutable std::map<std::string, Picture, std::less<>> m_unpacked;
};

} // namespace anypsp::media
