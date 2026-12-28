#include "font/pgf_font.hpp"

#include <algorithm>
#include <cstring>

namespace anypsp::font {
namespace {

constexpr uint32_t kPreambleSize = 12;
constexpr uint32_t kHeaderSize = 0x188;
constexpr uint32_t kMaxTable = 0x20000; // more characters than a code of 16 bits can name

uint32_t le16(const uint8_t* p) { return static_cast<uint32_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return le16(p) | (le16(p + 2) << 16); }
int32_t sle32(const uint8_t* p) { return static_cast<int32_t>(le32(p)); }

/// Reads numbers of any width, lowest bit first. Reading past the end gives zeros.
class BitReader {
public:
    explicit BitReader(const std::vector<uint8_t>& data, size_t bit = 0) : m_data(data), m_bit(bit) {}

    uint32_t read(uint32_t count) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < count; ++i, ++m_bit) {
            const size_t byte = m_bit / 8;
            if (byte < m_data.size()) value |= static_cast<uint32_t>((m_data[byte] >> (m_bit % 8)) & 1) << i;
        }
        return value;
    }
    int32_t read_signed(uint32_t count) {
        const uint32_t value = read(count), sign = 1u << (count - 1);
        return static_cast<int32_t>(value ^ sign) - static_cast<int32_t>(sign);
    }
    void align() { m_bit = m_bit / 8 * 8; }
    bool at_end() const { return m_bit / 8 >= m_data.size(); }

private:
    const std::vector<uint8_t>& m_data;
    size_t m_bit;
};

/// Runs of 4 bits: 0 to 7 repeats the next value 1 to 8 times, 8 to 15 copies the next 8 to 1.
std::vector<uint8_t> unpack(BitReader& bits, size_t size) {
    std::vector<uint8_t> values;
    values.reserve(size + 8);
    while (values.size() < size && !bits.at_end()) {
        const uint32_t run = bits.read(4);
        if (run < 8) {
            values.insert(values.end(), run + 1, static_cast<uint8_t>(bits.read(4)));
        } else {
            for (uint32_t i = run; i < 16; ++i) values.push_back(static_cast<uint8_t>(bits.read(4)));
        }
    }
    values.resize(size);
    return values;
}

} // namespace

std::unique_ptr<PgfFont> PgfFont::open(std::vector<uint8_t> file) {
    return open([data = std::move(file)](uint32_t position, uint32_t size, uint32_t count, uint8_t* to) {
        const uint64_t bytes = uint64_t{size} * count;
        if (position + bytes > data.size()) return false;
        if (bytes) std::memcpy(to, data.data() + position, static_cast<size_t>(bytes));
        return true;
    });
}

std::unique_ptr<PgfFont> PgfFont::open(const Reader& read) {
    auto font = std::unique_ptr<PgfFont>(new PgfFont());
    if (!font->load(read)) return nullptr;
    font->m_read = read;
    return font;
}

bool PgfFont::load(const Reader& read) {
    std::vector<uint8_t> header(kHeaderSize);
    if (!read(0, kPreambleSize, 1, header.data())) return false;
    const uint32_t header_size = le16(&header[2]), revision = le32(&header[8]);
    if (std::memcmp(&header[4], "PGF0", 4) != 0 || header_size < kHeaderSize || header_size > 0x1000) return false;
    header.resize(header_size);
    if (!read(kPreambleSize, header_size - kPreambleSize, 1, &header[kPreambleSize])) return false;

    const uint32_t characters = le32(&header[0x10]), pointers = le32(&header[0x14]);
    const uint32_t character_bits = le32(&header[0x18]), pointer_bits = le32(&header[0x1c]);
    const uint32_t shadows = le32(&header[0x16c]), shadow_bits = le32(&header[0x170]);
    if (characters > kMaxTable || pointers > kMaxTable || shadows > kMaxTable || character_bits > 32 ||
        pointer_bits > 32 || shadow_bits > 32) {
        return false;
    }
    m_bits_per_pixel = header[0x22];
    m_point_size = static_cast<float>(sle32(&header[0x24])) / 64.0f;
    m_resolution = static_cast<float>(sle32(&header[0x2c])) / 64.0f;
    const auto* name = reinterpret_cast<const char*>(&header[0x35]);
    m_name.assign(name, std::find(name, name + 64, '\0'));
    m_first = le16(&header[0xb6]);
    int32_t* const fields[] = {
        &m_metrics.max_ascender,  &m_metrics.max_descender, &m_metrics.max_left,      &m_metrics.max_base,
        &m_metrics.min_center,    &m_metrics.max_top,       &m_metrics.max_advance_x, &m_metrics.max_advance_y,
        &m_metrics.max_width,     &m_metrics.max_height,
    };
    for (uint32_t i = 0; i < std::size(fields); ++i) *fields[i] = sle32(&header[0xd4 + i * 4]);
    m_metrics.max_bitmap_width = static_cast<uint16_t>(le16(&header[0xfc]));
    m_metrics.max_bitmap_height = static_cast<uint16_t>(le16(&header[0xfe]));

    uint32_t position = header_size;
    m_table_bytes = 0;
    for (uint32_t i = 0; i < std::size(m_tables); ++i) {
        const uint32_t length = header[0x102 + i];
        std::vector<uint8_t> data(length * 8);
        if (length && !read(position, 8, length, data.data())) return false;
        for (uint32_t j = 0; j < length; ++j) m_tables[i].push_back({sle32(&data[j * 8]), sle32(&data[j * 8 + 4])});
        position += length * 8;
        m_table_bytes += length * 8;
    }

    const auto load_bits = [&](uint32_t length, uint32_t width, std::vector<uint32_t>& values) {
        const auto bytes = static_cast<uint32_t>((uint64_t{length} * width + 31) / 32 * 4);
        std::vector<uint8_t> data(bytes);
        if (bytes && !read(position, bytes, 1, data.data())) return false;
        BitReader bits(data);
        values.resize(length);
        for (auto& value : values) value = bits.read(width);
        position += bytes;
        m_table_bytes += bytes;
        return true;
    };
    std::vector<uint32_t> unused;
    if (!load_bits(shadows, shadow_bits, unused)) return false;
    // Revision 3 lists the ranges of codes that have characters: first codes, then lengths.
    if (revision == 3 && header_size >= kHeaderSize + 16) {
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t width = le32(&header[kHeaderSize + i * 8]), length = le32(&header[kHeaderSize + 4 + i * 8]);
            std::vector<uint32_t> values;
            if (width > 32 || length > kMaxTable || !load_bits(length * 2, width, values)) return false;
            for (uint32_t j = 0; j < length; ++j) m_ranges.push_back({values[j], values[length + j]});
        }
    }
    if (!load_bits(characters, character_bits, m_characters)) return false;
    if (!load_bits(pointers, pointer_bits, m_pointers)) return false;
    m_glyph_start = position;
    m_glyphs.resize(pointers);
    return true;
}

const std::vector<uint8_t>* PgfFont::glyph_data(uint32_t index) {
    // A character starts with its size in bytes. Its shadow follows it and has a size too.
    auto& data = m_glyphs[index];
    if (!data.empty()) return &data;
    if (!m_read) return nullptr;
    constexpr uint32_t kSizeMask = 0x3fff;
    const uint32_t position = m_glyph_start + m_pointers[index] * 4;
    uint8_t size[2] = {};
    if (!m_read(position, sizeof(size), 1, size)) return nullptr;
    const uint32_t own = le16(size) & kSizeMask;
    uint32_t total = own;
    if (own >= 2 && m_read(position + own, sizeof(size), 1, size)) total += le16(size) & kSizeMask;
    std::vector<uint8_t> loaded(total);
    if (total < 8 || !m_read(position, total, 1, loaded.data())) return nullptr;
    data = std::move(loaded);
    return &data;
}

Font::Result PgfFont::find(uint32_t code, bool shadow, Glyph& glyph) {
    if (code < m_first) return Result::Empty;
    uint32_t slot = code - m_first;
    if (!m_ranges.empty()) {
        uint32_t before = 0;
        const auto range = std::find_if(m_ranges.begin(), m_ranges.end(), [&](const Range& r) {
            if (code >= r.first && code - r.first < r.count) return true;
            before += r.count;
            return false;
        });
        if (range == m_ranges.end()) return Result::Missing;
        slot = before + (code - range->first);
    }
    if (slot >= m_characters.size() || m_characters[slot] >= m_pointers.size()) return Result::Missing;
    const auto* data = glyph_data(m_characters[slot]);
    if (!data) return Result::Missing;

    enum : uint32_t { kRows = 1, kColumns = 2, kDirection = 3, kSize = 4 }; // bits 3 to 5: the other tables
    glyph = {};
    const auto read_picture = [&](BitReader& bits, uint32_t& flags) {
        glyph.width = bits.read(7);
        glyph.height = bits.read(7);
        glyph.left = bits.read_signed(7);
        glyph.top = bits.read_signed(7);
        flags = bits.read(6);
    };
    const auto read_pixels = [&](BitReader& bits, uint32_t flags) {
        bits.align();
        auto values = unpack(bits, size_t{glyph.width} * glyph.height);
        if ((flags & kDirection) == kColumns) {
            glyph.pixels.resize(values.size());
            for (size_t i = 0; i < values.size(); ++i) {
                glyph.pixels[i % glyph.height * glyph.width + i / glyph.height] = values[i];
            }
        } else if ((flags & kDirection) == kRows) {
            glyph.pixels = std::move(values);
        } else {
            glyph.pixels.assign(values.size(), 0);
        }
    };

    BitReader bits(*data);
    const uint32_t size = bits.read(14);
    uint32_t flags = 0;
    read_picture(bits, flags);
    glyph.shadow_flags = static_cast<uint16_t>(bits.read(2) << 5);
    glyph.shadow_flags = static_cast<uint16_t>(glyph.shadow_flags | (bits.read(2) << 3));
    glyph.shadow_flags = static_cast<uint16_t>(glyph.shadow_flags | bits.read(3));
    glyph.shadow_id = static_cast<uint16_t>(bits.read(9));
    Pair values[4];
    for (uint32_t i = 0; i < std::size(values); ++i) {
        if (flags & (kSize << i)) {
            const uint32_t index = bits.read(8);
            if (index < m_tables[i].size()) values[i] = m_tables[i][index];
        } else {
            values[i].h = static_cast<int32_t>(bits.read(32));
            values[i].v = static_cast<int32_t>(bits.read(32));
        }
    }
    glyph.metric_width = values[0].h;
    glyph.metric_height = values[0].v;
    glyph.bearing_hx = values[1].h;
    glyph.bearing_vx = values[1].v;
    glyph.bearing_hy = values[2].h;
    glyph.bearing_vy = values[2].v;
    glyph.advance_h = values[3].h;
    glyph.advance_v = values[3].v;
    if (!shadow) {
        read_pixels(bits, flags);
        return Result::Found;
    }
    BitReader shadow_bits(*data, size_t{size} * 8 + 14);
    read_picture(shadow_bits, flags);
    read_pixels(shadow_bits, flags);
    return Result::Found;
}

} // namespace anypsp::font
