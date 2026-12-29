#include "media/resource_file.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <type_traits>

namespace anypsp::media {
namespace {

/// The decoder of a binary range coder whose probabilities adapt to what was read.
class RlzDecoder {
public:
    RlzDecoder(std::span<const uint8_t> packed, size_t most) : m_packed(packed), m_most(most) { m_chances.fill(0x80); }

    std::vector<uint8_t> run() {
        const uint32_t kind = byte();
        for (int i = 0; i < 4; ++i) m_value = m_value << 8 | byte();
        if (kind >= 0x80) { // stored as it is
            if (m_value > m_most || m_value > m_packed.size() - std::min(m_packed.size(), m_next)) return {};
            const auto start = m_packed.begin() + static_cast<std::ptrdiff_t>(m_next);
            return {start, start + static_cast<std::ptrdiff_t>(m_value)};
        }
        // `state` tells what came before: 0 after some single bytes, 6 or 7 after a copy.
        for (size_t state = 0;;) {
            if (m_next > m_packed.size() + 8) return {}; // reads zeros after the end
            const size_t position = m_out.size();
            if (!bit(kIsCopy + state)) {
                if (position == m_most) return {};
                const size_t before = position ? m_out.back() : 0;
                const size_t table = (((position & 7) << 8 | before) >> (kind & 31) & 7) * 255;
                uint32_t value = 1;
                while (value < 0x100) value = value << 1 | bit(table + value - 1);
                m_out.push_back(static_cast<uint8_t>(value));
                if (state > 0) --state;
                continue;
            }
            size_t length_bits = 0; // one more than there are, 0 for the shortest copy
            while (length_bits < 7 && bit(kIsCopy + 8 * (length_bits + 1) + state)) ++length_bits;
            uint32_t length = 1;
            if (length_bits > 0) {
                const size_t bits = length_bits - 1;
                length = number(bits, kLengths + bits * 32 + ((position << bits & 3) << 3) + state, 8);
                if (length == 0xff) return std::move(m_out);
            }
            // Copies of two or three bytes come from close by and have tables of their own.
            const bool shortest = length <= 2;
            const size_t tables = kDistanceBits + length_bits + (shortest ? 0 : 56);
            const int first = shortest ? 64 : 352;
            uint32_t steps = 1;
            int size = 0;
            bool more = false;
            do {
                size = static_cast<int>(steps << 4) - first;
                more = bit(tables + (steps << 3)) != 0;
                steps = steps << 1 | (more ? 1u : 0u);
            } while (size < 0);
            uint32_t distance = 1;
            if (more || size > 0) {
                if (!more) size -= 8;
                distance = number(static_cast<size_t>(size) / 8, kDistances + static_cast<size_t>(size), 1);
            }
            if (distance > position || length + 1 > m_most - position) return {};
            for (uint32_t i = 0; i <= length; ++i) m_out.push_back(m_out[m_out.size() - distance]);
            state = 6 + ((m_out.size() + 1) & 1);
        }
    }

private:
    // Where the groups of probabilities start; those for single bytes are at 0.
    static constexpr size_t kDistanceBits = 2032, kDistances = 2344, kIsCopy = 2488, kLengths = 2552;

    uint32_t byte() { return m_next < m_packed.size() ? m_packed[m_next++] : (++m_next, 0u); }
    void refill() {
        if (m_range > 0xffffffu) return;
        m_range <<= 8;
        m_value = m_value << 8 | byte();
    }
    uint32_t bit(size_t chance_at) {
        refill();
        uint8_t& chance = m_chances[chance_at];
        const uint32_t part = (m_range >> 8) * chance;
        chance = static_cast<uint8_t>(chance - (chance >> 3));
        if (m_value < part) {
            m_range = part;
            chance = static_cast<uint8_t>(chance + 31);
            return 1;
        }
        m_value -= part;
        m_range -= part;
        return 0;
    }
    /// A number of `bits` + 1 bits after a leading one. The middle ones are all as likely.
    uint32_t number(size_t bits, size_t chances, size_t step) {
        uint32_t result = 1;
        for (size_t i = 3; i <= std::min<size_t>(bits, 4); ++i) result = result << 1 | bit(chances + 3 * step);
        if (bits >= 5) {
            refill();
            for (size_t i = 5; i <= bits; ++i) {
                m_range >>= 1;
                const bool one = m_value < m_range;
                if (!one) m_value -= m_range;
                result = result << 1 | (one ? 1u : 0u);
            }
        }
        for (size_t i = 0; i <= std::min<size_t>(bits, 2); ++i) result = result << 1 | bit(chances + i * step);
        return result;
    }

    std::span<const uint8_t> m_packed;
    size_t m_most, m_next = 0;
    uint32_t m_range = 0xffffffffu, m_value = 0;
    std::array<uint8_t, 2800> m_chances{};
    std::vector<uint8_t> m_out;
};

constexpr uint32_t kNone = 0xffffffffu;
constexpr size_t kHeader = 0xa4, kEntry = 0x28, kMost = 16u << 20;
enum Packing : uint32_t { kStored = 0, kRlz = 2 };
enum Reference : uint16_t { kAction = 0x400, kText = 0x401, kPicture = 0x402 };

template <class T> std::optional<T> value_at(std::span<const uint8_t> data, size_t at) {
    if (at > data.size() || data.size() - at < sizeof(T)) return std::nullopt;
    T value;
    std::memcpy(&value, data.data() + at, sizeof(T));
    return value;
}

std::vector<uint8_t> part_of(const std::vector<uint8_t>& file, size_t at, size_t size) {
    if (at > file.size() || file.size() - at < size) return {};
    const auto start = file.begin() + static_cast<std::ptrdiff_t>(at);
    return {start, start + static_cast<std::ptrdiff_t>(size)};
}

/// One picture of colors or of numbers in a GIM file.
struct Plane {
    uint16_t format = 0, order = 0, width = 0, height = 0, bits = 0, pitch_align = 1, height_align = 1;
    std::vector<uint8_t> data;
};

void find_planes(const std::vector<uint8_t>& gim, size_t at, size_t end, int depth, std::map<uint16_t, Plane>& planes) {
    while (at < end && depth < 4) {
        const auto kind = value_at<uint16_t>(gim, at);
        const auto size = value_at<uint32_t>(gim, at + 4), start = value_at<uint32_t>(gim, at + 12);
        if (!kind || !size || !start || *size < 16 || *start < 16 || *start > *size || *size > end - at) return;
        if (*kind == 2 || *kind == 3) find_planes(gim, at + *start, at + *size, depth + 1, planes);
        if (*kind == 4 || *kind == 5) {
            const size_t head = at + *start;
            std::array<uint16_t, 9> words{};
            const auto pixels = value_at<uint32_t>(gim, head + 0x1c);
            if (!pixels || head + sizeof(words) > at + *size || head + *pixels > at + *size) return;
            std::memcpy(words.data(), gim.data() + head, sizeof(words));
            planes[*kind] = {words[2], words[3], words[4], words[5], words[6], words[7], words[8],
                             part_of(gim, head + *pixels, at + *size - head - *pixels)};
        }
        at += *size;
    }
}

uint32_t color_at(const Plane& plane, size_t start, size_t index) {
    if (plane.format == 3) return value_at<uint32_t>(plane.data, start + index * 4).value_or(0);
    const uint32_t raw = value_at<uint16_t>(plane.data, start + index * 2).value_or(0);
    const auto part = [&](uint32_t shift, uint32_t bits) { return (raw >> shift & ((1u << bits) - 1u)) * 255u / ((1u << bits) - 1u); };
    switch (plane.format) {
    case 0: return part(0, 5) | part(5, 6) << 8 | part(11, 5) << 16 | 0xff000000u;
    case 1: return part(0, 5) | part(5, 5) << 8 | part(10, 5) << 16 | part(15, 1) << 24;
    default: return part(0, 4) | part(4, 4) << 8 | part(8, 4) << 16 | part(12, 4) << 24;
    }
}

ResourceFile::Picture read_gim(const std::vector<uint8_t>& gim) {
    std::map<uint16_t, Plane> planes;
    if (gim.size() < 16 || std::memcmp(gim.data(), "MIG.", 4) != 0) return {};
    find_planes(gim, 16, gim.size(), 0, planes);
    const Plane& plane = planes[4];
    const Plane& colors = planes[5];
    const bool numbered = plane.format == 4 || plane.format == 5;
    if (plane.format > 5 || plane.width == 0 || plane.height == 0 || plane.width > 1024 || plane.height > 1024) return {};
    if (numbered && (colors.data.empty() || colors.format > 3)) return {};
    const uint32_t bits = plane.format == 3 ? 32 : plane.format == 4 ? 4 : plane.format == 5 ? 8 : 16;
    const size_t align = std::max<size_t>(plane.pitch_align, 1);
    const size_t row = ((plane.width * bits + 7) / 8 + align - 1) / align * align;
    if (plane.order != 0 && row % 16 != 0) return {};
    const auto place = [&](size_t x, size_t y) { // of a byte; the other order is in blocks of 16 x 8
        return plane.order == 0 ? y * row + x : y / 8 * 8 * row + x / 16 * 128 + y % 8 * 16 + x % 16;
    };
    ResourceFile::Picture result{plane.width, plane.height, {}};
    result.pixels.reserve(static_cast<size_t>(plane.width) * plane.height);
    for (size_t y = 0; y < plane.height; ++y) {
        for (size_t x = 0; x < plane.width; ++x) {
            const size_t at = place(x * bits / 8, y);
            if (at >= plane.data.size()) return {};
            if (!numbered) {
                result.pixels.push_back(color_at(plane, at, 0));
                continue;
            }
            const uint32_t raw = plane.data[at];
            result.pixels.push_back(color_at(colors, 0, bits == 8 ? raw : raw >> (x & 1) * 4 & 15u));
        }
    }
    return result;
}

} // namespace

std::vector<uint8_t> unpack_rlz(std::span<const uint8_t> packed, size_t most) { return RlzDecoder(packed, most).run(); }

std::unique_ptr<ResourceFile> ResourceFile::open(std::vector<uint8_t> file) {
    auto result = std::make_unique<ResourceFile>();
    return result->load(std::move(file)) ? std::move(result) : nullptr;
}

template <class T> bool ResourceFile::read(const std::vector<uint8_t>& from, size_t at, T& value) const {
    static_assert(std::is_trivially_copyable_v<T>);
    if (at > from.size() || from.size() - at < sizeof(T)) return false;
    std::memcpy(&value, from.data() + at, sizeof(T));
    return true;
}

bool ResourceFile::entry(size_t at, Entry& entry) const {
    std::array<uint32_t, 6> words{};
    if (!read(m_index, at, words)) return false;
    entry = {words[0] & 0xffu, words[1], words[3], words[4], words[5]};
    return true;
}

std::string ResourceFile::string_at(uint32_t table, uint32_t offset) const {
    std::string result;
    if (offset == kNone || table == kNone) return result;
    for (size_t at = size_t{table} + offset; at < m_index.size() && m_index[at] != 0; ++at) {
        result += static_cast<char>(m_index[at]);
    }
    return result;
}

/// Calls `use` with the place of each entry directly below another one.
template <class Use> void ResourceFile::each(size_t table, const Use& use) const {
    Entry head, one;
    if (!entry(table, head)) return;
    size_t at = table + (head.head ? head.head : kEntry);
    for (uint32_t i = 0; i < head.count && entry(at, one); ++i) {
        use(at, one);
        if (one.next == 0) break;
        at += one.next;
    }
}

bool ResourceFile::load(std::vector<uint8_t> file) {
    std::array<uint32_t, kHeader / 4> header{};
    if (!read(file, 0, header) || header[0] != 0x46525000u) return false;
    m_file = std::move(file);
    const uint32_t packing = header[3] >> 4;
    if (packing == kStored) {
        m_index = m_file;
    } else if (packing == kRlz) {
        std::array<uint32_t, 3> sizes{}; // packed, unpacked, of the longest text
        if (!read(m_file, kHeader, sizes) || sizes[1] > kMost) return false;
        const auto rest = unpack_rlz(part_of(m_file, kHeader + sizeof(sizes), sizes[0]), sizes[1]);
        if (rest.empty() || rest.size() != sizes[1]) return false;
        m_index = part_of(m_file, 0, kHeader);
        m_index.insert(m_index.end(), rest.begin(), rest.end());
    } else {
        return false;
    }
    const uint32_t text_table = header[6], text_data = header[14], text_size = header[15];
    m_pictures = header[9];
    m_objects = header[12];
    m_names = header[16];
    m_actions = header[18];
    m_picture_data = header[32];
    if (m_pictures == kNone) return false;
    each(m_pictures, [&](size_t at, const Entry& one) {
        const std::string name = name_at(one.name);
        m_picture_places.emplace(name, static_cast<uint32_t>(at));
        m_picture_names.emplace(static_cast<uint32_t>(at), name);
    });

    // The words of each language, packed on their own.
    std::map<uint32_t, std::vector<uint8_t>> words;
    for (size_t at = text_data; packing == kRlz && text_data != kNone && at - text_data < text_size;) {
        struct { uint16_t language, one; uint32_t whole, packed, unpacked; } block{};
        if (!read(m_file, at, block) || block.whole < sizeof(block) || block.unpacked > kMost) break;
        words[block.language] = unpack_rlz(part_of(m_file, at + sizeof(block), block.packed), block.unpacked);
        at += block.whole;
    }
    if (text_table == kNone) return true;
    each(text_table, [&](size_t at, const Entry&) {
        struct { uint16_t language, format; uint32_t count; } list{};
        if (!read(m_index, at + kEntry, list) || list.format != 1 || list.count > 10000) return; // UTF-16
        auto& texts = m_texts[list.language];
        for (uint32_t i = 0; i < list.count; ++i) {
            std::array<uint32_t, 3> text{}; // name, bytes, place
            std::u16string result;
            if (!read(m_index, at + kEntry + sizeof(list) + i * sizeof(text), text)) break;
            for (uint32_t k = 0; text[2] != kNone && k + 1 < text[1]; k += 2) {
                char16_t c = 0;
                if (!read(words[list.language], size_t{text[2]} + k, c) || c == 0) break;
                result += c;
            }
            texts.push_back(std::move(result));
        }
    });
    return true;
}

const ResourceFile::Picture* ResourceFile::picture(std::string_view name) const {
    const auto place = m_picture_places.find(name);
    if (place == m_picture_places.end()) return nullptr;
    const auto [known, added] = m_unpacked.try_emplace(std::string(name));
    if (added) {
        struct { uint16_t format, packing; uint32_t packed, offset, unpacked; } info{};
        constexpr uint16_t kGim = 5;
        if (read(m_index, place->second + kEntry, info) && info.format == kGim) {
            auto data = part_of(m_file, size_t{m_picture_data} + info.offset, info.packed);
            if (info.packing == kRlz) data = unpack_rlz(data, std::min<size_t>(info.unpacked, kMost));
            if (info.packing == kRlz || info.packing == kStored) known->second = read_gim(data);
        }
    }
    return known->second.pixels.empty() ? nullptr : &known->second;
}

void ResourceFile::add_elements(size_t parent, float x, float y, int depth, std::vector<Element>& elements) const {
    if (depth > 16) return;
    each(parent, [&](size_t at, const Entry& one) {
        std::array<float, 13> place{}; // x y z, red green blue alpha, width height depth, scale
        Element element;
        enum { kPlane = 2, kButton = 3, kWords = 13 };
        if (!read(m_index, at + kEntry, place) || !read(m_index, at + kEntry + 52, element.anchor)) return;
        element.name = name_at(one.name);
        element.x = x + place[0];
        element.y = y + place[1];
        element.width = place[7];
        element.height = place[8];
        struct { uint16_t kind, unused; uint32_t place; } start{}, reference{};
        read(m_index, at + kEntry + 56, start);
        read(m_index, at + kEntry + 64, reference);
        if (start.kind == kAction) element.start = string_at(m_actions, start.place);
        if (one.kind == kPlane || one.kind == kButton) {
            element.kind = one.kind == kPlane ? Kind::Plane : Kind::Button;
            const auto name = m_picture_names.find(reference.place);
            if (reference.kind == kPicture && name != m_picture_names.end()) element.picture = name->second;
            uint32_t stretching = 0;
            element.keeps_edges = one.kind == kPlane && read(m_index, at + kEntry + 72, stretching) && stretching == 0x30000u;
        } else if (one.kind == kWords) {
            element.kind = Kind::Text;
            if (reference.kind == kText) element.text = reference.place;
            read(m_index, at + kEntry + 88, element.text_size);
        } else {
            return;
        }
        elements.push_back(element);
        add_elements(at, element.x, element.y, depth + 1, elements);
    });
}

std::vector<ResourceFile::Element> ResourceFile::page(std::string_view name) const {
    std::vector<Element> result;
    if (m_objects == kNone) return result;
    each(m_objects, [&](size_t at, const Entry& one) {
        if (result.empty() && name_at(one.name) == name) add_elements(at, 0, 0, 0, result);
    });
    return result;
}

std::u16string ResourceFile::text(uint32_t language, size_t number) const {
    const auto texts = m_texts.find(language);
    return texts != m_texts.end() && number < texts->second.size() ? texts->second[number] : std::u16string{};
}

} // namespace anypsp::media
