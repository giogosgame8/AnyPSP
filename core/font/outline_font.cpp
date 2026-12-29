#include "font/outline_font.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>

namespace anypsp::font {
namespace {

using Point = Outlines::Point;

constexpr uint32_t kMaxDepth = 6;       // of characters made of others
constexpr uint32_t kMaxPoints = 0x4000; // of one character
constexpr int kCurveSteps = 6;

/// Adds a closed line of points on the curve and control points between them.
void add_contour(const std::vector<Point>& points, const std::vector<bool>& on, Outlines::Shape& shape) {
    if (points.size() < 2) return;
    const auto middle = [](Point a, Point b) { return Point{(a.x + b.x) / 2, (a.y + b.y) / 2}; };
    const size_t size = points.size();
    size_t first = 0;
    while (first < size && !on[first]) ++first;
    // Without any point on the curve, it starts between two control points.
    const Point start = first < size ? points[first] : middle(points[size - 1], points[0]);
    const size_t offset = first < size ? first + 1 : 0, count = first < size ? size - 1 : size;

    std::vector<Point> line{start};
    Point from = start, control{};
    bool curve = false;
    const auto end_at = [&](Point to) {
        if (curve) {
            for (int i = 1; i < kCurveSteps; ++i) {
                const float t = static_cast<float>(i) / kCurveSteps, s = 1.0f - t;
                line.push_back({s * s * from.x + 2 * s * t * control.x + t * t * to.x,
                                s * s * from.y + 2 * s * t * control.y + t * t * to.y});
            }
        }
        line.push_back(to);
        from = to;
        curve = false;
    };
    for (size_t i = 0; i < count; ++i) {
        const size_t at = (offset + i) % size;
        if (on[at]) {
            end_at(points[at]);
        } else {
            if (curve) end_at(middle(control, points[at]));
            control = points[at];
            curve = true;
        }
    }
    end_at(start);
    shape.push_back(std::move(line));
}

/// Fills shapes: adds up how much of each pixel lies to the right of the lines.
class Raster {
public:
    Raster(int width, int height) : m_width(width), m_height(height), m_cells(size_t(width + 2) * size_t(height)) {}

    /// Coordinates are pixels from the top left corner, inside of the picture.
    void line(Point a, Point b) {
        if (a.y == b.y) return;
        const float direction = a.y < b.y ? 1.0f : -1.0f;
        if (a.y > b.y) std::swap(a, b);
        const float slope = (b.x - a.x) / (b.y - a.y);
        for (int row = std::max(0, static_cast<int>(a.y)); row < m_height && static_cast<float>(row) < b.y; ++row) {
            const float top = std::max(a.y, static_cast<float>(row)), bottom = std::min(b.y, static_cast<float>(row + 1));
            if (bottom <= top) continue;
            float x0 = a.x + (top - a.y) * slope, x1 = a.x + (bottom - a.y) * slope;
            if (x0 > x1) std::swap(x0, x1);
            span(row, x0, x1, direction * (bottom - top));
        }
    }

    std::vector<float> coverage() const {
        std::vector<float> out(size_t(m_width) * size_t(m_height));
        for (int y = 0; y < m_height; ++y) {
            float sum = 0.0f;
            for (int x = 0; x < m_width; ++x) {
                sum += m_cells[index(x, y)];
                out[size_t(y) * size_t(m_width) + size_t(x)] = std::min(1.0f, std::fabs(sum));
            }
        }
        return out;
    }

private:
    size_t index(int x, int y) const { return size_t(y) * size_t(m_width + 2) + size_t(x); }

    /// A piece of a line within one row, `height` tall, from x0 to x1.
    void span(int row, float x0, float x1, float height) {
        x0 = std::clamp(x0, 0.0f, static_cast<float>(m_width));
        x1 = std::clamp(x1, 0.0f, static_cast<float>(m_width));
        const int first = static_cast<int>(x0), last = static_cast<int>(x1);
        const float length = x1 - x0;
        for (int x = first; x <= last; ++x) {
            const float from = std::max(x0, static_cast<float>(x)), to = std::min(x1, static_cast<float>(x + 1));
            const float part = length > 0.0f ? height * std::max(0.0f, to - from) / length : height;
            const float right = static_cast<float>(x + 1) - (from + to) / 2; // of the pixel, on average
            m_cells[index(x, row)] += part * right;
            m_cells[index(x + 1, row)] += part * (1.0f - right);
        }
    }

    int m_width, m_height;
    std::vector<float> m_cells;
};

/// The shadow of a character is a blurred picture of half its size with a border of 4 pixels.
void make_shadow(Glyph& glyph) {
    constexpr int kBorder = 4, kReach = 4;
    const int width = static_cast<int>(glyph.width), height = static_cast<int>(glyph.height);
    const int out_width = width / 2 + 2 * kBorder, out_height = height / 2 + 2 * kBorder;
    std::vector<uint8_t> out(size_t(out_width) * size_t(out_height));
    for (int y = 0; y < out_height; ++y) {
        for (int x = 0; x < out_width; ++x) {
            int sum = 0, weights = 0;
            for (int dy = -kReach; dy <= kReach; ++dy) {
                for (int dx = -kReach; dx <= kReach; ++dx) {
                    const int weight = (kReach + 1 - std::abs(dx)) * (kReach + 1 - std::abs(dy));
                    const int sx = (x + dx - kBorder) * 2, sy = (y + dy - kBorder) * 2;
                    weights += weight;
                    if (sx < 0 || sy < 0 || sx >= width || sy >= height) continue;
                    sum += weight * glyph.pixels[size_t(sy) * size_t(width) + size_t(sx)];
                }
            }
            out[size_t(y) * size_t(out_width) + size_t(x)] = static_cast<uint8_t>((sum + weights / 2) / weights);
        }
    }
    glyph.width = static_cast<uint32_t>(out_width);
    glyph.height = static_cast<uint32_t>(out_height);
    glyph.left = glyph.left / 2 - kBorder;
    glyph.top = glyph.top / 2 + kBorder;
    glyph.pixels = std::move(out);
}

} // namespace

uint32_t Outlines::u8(uint64_t at) const { return at < m_file.size() ? m_file[static_cast<size_t>(at)] : 0u; }
uint32_t Outlines::u16(uint64_t at) const { return (u8(at) << 8) | u8(at + 1); }
uint32_t Outlines::u32(uint64_t at) const { return (u16(at) << 16) | u16(at + 2); }
int32_t Outlines::s16(uint64_t at) const { return static_cast<int16_t>(u16(at)); }

Outlines::Table Outlines::table(uint32_t start, const char* name) const {
    const uint32_t count = u16(uint64_t{start} + 4);
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t entry = uint64_t{start} + 12 + i * 16;
        if (entry + 16 > m_file.size()) break;
        if (std::memcmp(&m_file[static_cast<size_t>(entry)], name, 4) == 0) return {u32(entry + 8), u32(entry + 12)};
    }
    return {};
}

std::shared_ptr<const Outlines> Outlines::open(std::vector<uint8_t> file) {
    auto font = std::make_shared<Outlines>();
    font->m_file = std::move(file);
    if (font->m_file.size() < 12) return nullptr;
    const uint32_t start = std::memcmp(font->m_file.data(), "ttcf", 4) == 0 ? font->u32(12) : 0u;
    const auto head = font->table(start, "head"), hhea = font->table(start, "hhea"), maxp = font->table(start, "maxp"),
               cmap = font->table(start, "cmap");
    font->m_loca = font->table(start, "loca");
    font->m_glyf = font->table(start, "glyf");
    font->m_hmtx = font->table(start, "hmtx");
    if (!head.offset || !hhea.offset || !maxp.offset || !cmap.offset || !font->m_loca.offset || !font->m_glyf.offset ||
        !font->m_hmtx.offset) {
        return nullptr;
    }
    font->m_units = static_cast<float>(std::max(1u, font->u16(uint64_t{head.offset} + 18)));
    font->m_long_offsets = font->u16(uint64_t{head.offset} + 50) != 0;
    font->m_glyphs = font->u16(uint64_t{maxp.offset} + 4);
    font->m_advances = font->u16(uint64_t{hhea.offset} + 34);
    const uint32_t maps = font->u16(uint64_t{cmap.offset} + 2);
    for (uint32_t i = 0; i < maps; ++i) {
        const uint64_t entry = uint64_t{cmap.offset} + 4 + i * 8;
        const uint32_t platform = font->u16(entry), encoding = font->u16(entry + 2);
        const uint32_t at = cmap.offset + font->u32(entry + 4), format = font->u16(at);
        const bool unicode = platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10));
        if (unicode && (format == 4 || format == 12) && format > font->m_map_format) {
            font->m_map = at;
            font->m_map_format = format;
        }
    }
    return font->m_map && font->m_glyphs && font->m_advances ? font : nullptr;
}

uint32_t Outlines::index(uint32_t code) const {
    const uint64_t map = m_map;
    uint32_t found = 0;
    if (m_map_format == 12) {
        uint32_t low = 0, high = std::min(u32(map + 12), static_cast<uint32_t>(m_file.size() / 12));
        while (low < high) {
            const uint32_t at = (low + high) / 2;
            const uint64_t group = map + 16 + uint64_t{at} * 12;
            if (code > u32(group + 4)) low = at + 1;
            else if (code < u32(group)) high = at;
            else { found = u32(group + 8) + (code - u32(group)); break; }
        }
    } else if (code <= 0xffff) {
        const uint32_t segments = u16(map + 6) / 2;
        uint32_t low = 0, high = segments;
        while (low < high) {
            const uint32_t at = (low + high) / 2;
            if (code > u16(map + 14 + at * 2)) low = at + 1;
            else high = at;
        }
        const uint64_t starts = map + 16 + segments * 2, deltas = starts + segments * 2, offsets = deltas + segments * 2;
        if (low < segments && code >= u16(starts + low * 2)) {
            const uint32_t delta = u16(deltas + low * 2), offset = u16(offsets + low * 2);
            if (offset == 0) {
                found = (code + delta) & 0xffff;
            } else {
                found = u16(offsets + low * 2 + offset + uint64_t{code - u16(starts + low * 2)} * 2);
                if (found) found = (found + delta) & 0xffff;
            }
        }
    }
    return found < m_glyphs ? found : 0u;
}

float Outlines::advance(uint32_t index) const {
    return static_cast<float>(u16(uint64_t{m_hmtx.offset} + std::min(index, m_advances - 1) * 4)) / m_units;
}

Outlines::Shape Outlines::shape(uint32_t index) const {
    Shape shape;
    add_shape(index, {1.0f / m_units, 0.0f, 0.0f, 1.0f / m_units, 0.0f, 0.0f}, 0, shape);
    return shape;
}

void Outlines::add_shape(uint32_t index, const float (&matrix)[6], uint32_t depth, Shape& shape) const {
    if (index >= m_glyphs || depth > kMaxDepth || shape.size() > kMaxPoints) return;
    const uint64_t loca = m_loca.offset;
    const uint32_t begin = m_long_offsets ? u32(loca + index * 4) : u16(loca + index * 2) * 2;
    const uint32_t end = m_long_offsets ? u32(loca + index * 4 + 4) : u16(loca + index * 2 + 2) * 2;
    if (end <= begin || end > m_glyf.length) return;
    uint64_t at = uint64_t{m_glyf.offset} + begin;
    const int32_t contours = s16(at);
    at += 10;

    if (contours < 0) {
        enum : uint32_t { kWords = 1, kOffsets = 2, kScale = 8, kMore = 0x20, kTwoScales = 0x40, kMatrix = 0x80 };
        for (uint32_t flags = kMore, parts = 0; (flags & kMore) && parts < 64; ++parts) {
            flags = u16(at);
            const uint32_t part = u16(at + 2);
            at += 4;
            float dx = 0.0f, dy = 0.0f;
            if (flags & kOffsets) {
                dx = static_cast<float>(flags & kWords ? s16(at) : static_cast<int8_t>(u8(at)));
                dy = static_cast<float>(flags & kWords ? s16(at + 2) : static_cast<int8_t>(u8(at + 1)));
            }
            at += flags & kWords ? 4 : 2;
            float a = 1.0f, b = 0.0f, c = 0.0f, d = 1.0f;
            const auto fraction = [&] { at += 2; return static_cast<float>(s16(at - 2)) / 16384.0f; };
            if (flags & kScale) {
                a = d = fraction();
            } else if (flags & kTwoScales) {
                a = fraction();
                d = fraction();
            } else if (flags & kMatrix) {
                a = fraction();
                b = fraction();
                c = fraction();
                d = fraction();
            }
            const float combined[6] = {
                a * matrix[0] + b * matrix[2],   a * matrix[1] + b * matrix[3],
                c * matrix[0] + d * matrix[2],   c * matrix[1] + d * matrix[3],
                dx * matrix[0] + dy * matrix[2] + matrix[4], dx * matrix[1] + dy * matrix[3] + matrix[5],
            };
            add_shape(part, combined, depth + 1, shape);
        }
        return;
    }

    std::vector<uint32_t> ends(static_cast<size_t>(contours));
    for (auto& last : ends) { last = u16(at); at += 2; }
    if (ends.empty() || ends.back() >= kMaxPoints) return;
    const uint32_t count = ends.back() + 1;
    at += 2 + u16(at); // instructions
    enum : uint32_t { kOn = 1, kShortX = 2, kShortY = 4, kRepeat = 8, kSameX = 0x10, kSameY = 0x20 };
    std::vector<uint32_t> flags;
    while (flags.size() < count) {
        const uint32_t flag = u8(at++);
        flags.insert(flags.end(), 1 + (flag & kRepeat ? u8(at++) : 0u), flag);
    }
    std::vector<Point> points(count);
    const auto read_axis = [&](uint32_t is_short, uint32_t same, float Point::* axis) {
        int32_t value = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (flags[i] & is_short) {
                const auto step = static_cast<int32_t>(u8(at++));
                value += flags[i] & same ? step : -step;
            } else if (!(flags[i] & same)) {
                value += s16(at);
                at += 2;
            }
            points[i].*axis = static_cast<float>(value);
        }
    };
    read_axis(kShortX, kSameX, &Point::x);
    read_axis(kShortY, kSameY, &Point::y);
    uint32_t first = 0;
    for (const uint32_t last : ends) {
        if (last < first || last >= count) break;
        std::vector<Point> contour;
        std::vector<bool> on;
        for (uint32_t i = first; i <= last; ++i) {
            contour.push_back({points[i].x * matrix[0] + points[i].y * matrix[2] + matrix[4],
                               points[i].x * matrix[1] + points[i].y * matrix[3] + matrix[5]});
            on.push_back((flags[i] & kOn) != 0);
        }
        add_contour(contour, on, shape);
        first = last + 1;
    }
}

Drawing draw(const Outlines::Shape& shape, float across, float up) {
    Point low{1e9f, 1e9f}, high{-1e9f, -1e9f};
    for (const auto& line : shape) {
        for (const auto& point : line) {
            low = {std::min(low.x, point.x * across), std::min(low.y, point.y * up)};
            high = {std::max(high.x, point.x * across), std::max(high.y, point.y * up)};
        }
    }
    Drawing result;
    if (!(high.x > low.x && high.y > low.y && high.x - low.x < 1024.0f && high.y - low.y < 1024.0f)) return result;
    result.left = static_cast<int>(std::floor(low.x));
    result.top = static_cast<int>(std::ceil(high.y));
    const int width = static_cast<int>(std::ceil(high.x)) - result.left;
    const int height = result.top - static_cast<int>(std::floor(low.y));
    Raster raster(width, height);
    const auto place = [&](Point p) {
        return Point{p.x * across - static_cast<float>(result.left), static_cast<float>(result.top) - p.y * up};
    };
    for (const auto& line : shape) {
        for (size_t i = 1; i < line.size(); ++i) raster.line(place(line[i - 1]), place(line[i]));
    }
    result.width = static_cast<uint32_t>(width);
    result.height = static_cast<uint32_t>(height);
    result.coverage = raster.coverage();
    return result;
}

OutlineFont::OutlineFont(std::vector<std::shared_ptr<const Outlines>> sources, const Metrics& metrics,
                         float point_size, float resolution, uint32_t glyph_count)
    : m_sources(std::move(sources)), m_metrics(metrics), m_point_size(point_size), m_resolution(resolution),
      m_glyph_count(glyph_count) {}

Font::Result OutlineFont::find(uint32_t code, bool shadow, Glyph& glyph) {
    constexpr uint32_t kFirst = 0x20;
    if (code < kFirst) return Result::Empty;
    const float size = m_point_size * m_resolution / 72.0f; // in pixels
    Outlines::Shape shape;
    float advance = 0.0f;
    if (m_sources.empty()) {
        advance = code >= 0x1100 ? 1.0f : 0.5f;
        const float right = advance - 0.1f;
        if (code != 0x20 && code != 0x3000) {
            shape.push_back({{0.1f, 0.0f}, {right, 0.0f}, {right, 0.7f}, {0.1f, 0.7f}, {0.1f, 0.0f}});
            shape.push_back({{0.17f, 0.07f}, {0.17f, 0.63f}, {right - 0.07f, 0.63f}, {right - 0.07f, 0.07f}, {0.17f, 0.07f}});
        }
    } else {
        const auto source = std::find_if(m_sources.begin(), m_sources.end(),
                                         [&](const auto& candidate) { return candidate->index(code) != 0; });
        if (source == m_sources.end()) return Result::Missing;
        const uint32_t index = (*source)->index(code);
        advance = (*source)->advance(index);
        shape = (*source)->shape(index);
    }

    glyph = {};
    const auto fixed = [&](float value) { return static_cast<int32_t>(std::lround(value * size * 64.0f)); };
    glyph.advance_h = std::min(fixed(advance), m_metrics.max_advance_x);
    glyph.advance_v = m_metrics.max_advance_y;
    glyph.bearing_vy = m_metrics.max_ascender + 1;
    Point low{1e9f, 1e9f}, high{-1e9f, -1e9f};
    for (const auto& line : shape) {
        for (const auto& point : line) {
            low = {std::min(low.x, point.x), std::min(low.y, point.y)};
            high = {std::max(high.x, point.x), std::max(high.y, point.y)};
        }
    }
    if (high.x > low.x && high.y > low.y && high.x - low.x < 16.0f && high.y - low.y < 16.0f) {
        glyph.metric_width = fixed(high.x - low.x);
        glyph.metric_height = fixed(high.y - low.y);
        glyph.bearing_hx = fixed(low.x);
        glyph.bearing_hy = fixed(high.y);
        glyph.bearing_vx = -glyph.metric_width / 2;
        glyph.bearing_vy -= glyph.bearing_hy;
        glyph.left = static_cast<int32_t>(std::floor(low.x * size));
        glyph.top = static_cast<int32_t>(std::ceil(high.y * size));
        // Programs make room for the largest picture that the font promises.
        const int width = std::min<int>(static_cast<int>(std::ceil(high.x * size)) - glyph.left, m_metrics.max_bitmap_width);
        const int height = std::min<int>(glyph.top - static_cast<int>(std::floor(low.y * size)), m_metrics.max_bitmap_height);
        if (width > 0 && height > 0) {
            Raster raster(width, height);
            const auto place = [&](Point p) {
                return Point{p.x * size - static_cast<float>(glyph.left), static_cast<float>(glyph.top) - p.y * size};
            };
            for (const auto& line : shape) {
                for (size_t i = 1; i < line.size(); ++i) raster.line(place(line[i - 1]), place(line[i]));
            }
            glyph.width = static_cast<uint32_t>(width);
            glyph.height = static_cast<uint32_t>(height);
            for (const float value : raster.coverage()) {
                glyph.pixels.push_back(static_cast<uint8_t>(std::lround(value * 15.0f)));
            }
        }
    }
    if (shadow) make_shadow(glyph);
    return Result::Found;
}

std::vector<std::shared_ptr<const Outlines>> installed_fonts(const Look& look) {
    using Script = Look::Script;
    std::vector<std::string> names;
    if (const char* own = std::getenv("ANYPSP_FONT")) names.push_back(own);
    const auto add = [&](std::initializer_list<const char*> list) { names.insert(names.end(), list.begin(), list.end()); };
    if (look.script == Script::Japanese) {
        add({"YuGothB.ttc", "meiryob.ttc", "meiryo.ttc", "msgothic.ttc", "truetype/fonts-japanese-gothic.ttf",
             "opentype/ipafont-gothic/ipagp.ttf", "truetype/takao-gothic/TakaoPGothic.ttf", "truetype/vlgothic/VL-PGothic-Regular.ttf",
             "OTF/ipagp.ttf", "Arial Unicode.ttf"});
    } else if (look.script == Script::Korean) {
        add({"malgun.ttf", "gulim.ttc", "truetype/nanum/NanumGothic.ttf", "nanum/NanumGothic.ttf", "Arial Unicode.ttf"});
    }
    // One name for each of regular, italic, bold and bold italic.
    const size_t style = (look.bold ? 2u : 0u) + (look.italic ? 1u : 0u);
    using Styles = const char* [4];
    static constexpr Styles kSans[] = {
        {"arial.ttf", "ariali.ttf", "arialbd.ttf", "arialbi.ttf"},
        {"Arial.ttf", "Arial Italic.ttf", "Arial Bold.ttf", "Arial Bold Italic.ttf"},
        {"truetype/liberation/LiberationSans-Regular.ttf", "truetype/liberation/LiberationSans-Italic.ttf",
         "truetype/liberation/LiberationSans-Bold.ttf", "truetype/liberation/LiberationSans-BoldItalic.ttf"},
        {"liberation/LiberationSans-Regular.ttf", "liberation/LiberationSans-Italic.ttf",
         "liberation/LiberationSans-Bold.ttf", "liberation/LiberationSans-BoldItalic.ttf"},
        {"truetype/dejavu/DejaVuSans.ttf", "truetype/dejavu/DejaVuSans-Oblique.ttf",
         "truetype/dejavu/DejaVuSans-Bold.ttf", "truetype/dejavu/DejaVuSans-BoldOblique.ttf"},
        {"TTF/DejaVuSans.ttf", "TTF/DejaVuSans-Oblique.ttf", "TTF/DejaVuSans-Bold.ttf", "TTF/DejaVuSans-BoldOblique.ttf"},
    };
    static constexpr Styles kSerif[] = {
        {"times.ttf", "timesi.ttf", "timesbd.ttf", "timesbi.ttf"},
        {"Times New Roman.ttf", "Times New Roman Italic.ttf", "Times New Roman Bold.ttf", "Times New Roman Bold Italic.ttf"},
        {"truetype/liberation/LiberationSerif-Regular.ttf", "truetype/liberation/LiberationSerif-Italic.ttf",
         "truetype/liberation/LiberationSerif-Bold.ttf", "truetype/liberation/LiberationSerif-BoldItalic.ttf"},
        {"liberation/LiberationSerif-Regular.ttf", "liberation/LiberationSerif-Italic.ttf",
         "liberation/LiberationSerif-Bold.ttf", "liberation/LiberationSerif-BoldItalic.ttf"},
        {"truetype/dejavu/DejaVuSerif.ttf", "truetype/dejavu/DejaVuSerif.ttf", "truetype/dejavu/DejaVuSerif-Bold.ttf",
         "truetype/dejavu/DejaVuSerif-Bold.ttf"},
    };
    if (look.serif) {
        for (const auto& styles : kSerif) names.push_back(styles[style]);
    }
    for (const auto& styles : kSans) names.push_back(styles[style]);

    namespace fs = std::filesystem;
    std::vector<fs::path> folders{fs::path{}};
#ifdef _WIN32
    const char* windows = std::getenv("SystemRoot");
    folders.push_back(fs::path(windows ? windows : "C:\\Windows") / "Fonts");
#else
    for (const char* folder : {"/usr/share/fonts", "/usr/local/share/fonts", "/Library/Fonts", "/System/Library/Fonts",
                               "/System/Library/Fonts/Supplemental"}) {
        folders.push_back(folder);
    }
#endif
    // A file is loaded once, however many styles and libraries use it.
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const Outlines>> loaded;
    const std::lock_guard lock(mutex);
    std::vector<std::shared_ptr<const Outlines>> fonts;
    for (const auto& name : names) {
        for (const auto& folder : folders) {
            const fs::path path = folder / fs::path(name);
            if (!path.is_absolute()) continue;
            const std::string key = path.string();
            auto known = loaded.find(key);
            if (known == loaded.end()) {
                std::shared_ptr<const Outlines> font;
                if (std::ifstream file(path, std::ios::binary); file) {
                    font = Outlines::open({std::istreambuf_iterator<char>(file), {}});
                }
                known = loaded.emplace(key, std::move(font)).first;
            }
            if (!known->second || std::find(fonts.begin(), fonts.end(), known->second) != fonts.end()) continue;
            fonts.push_back(known->second);
            // One font of the right look is enough for Latin letters, others need one more for symbols.
            if (fonts.size() >= (look.script == Script::Latin ? 1u : 2u)) return fonts;
        }
    }
    return fonts;
}

} // namespace anypsp::font
