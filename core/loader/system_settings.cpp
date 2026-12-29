#include "loader/system_settings.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

namespace anypsp::loader {
namespace {

// The layout was seen by comparing files that the menu had written with what was chosen in it. The list has 256 places
// for categories. A category names the blocks with its rows; the first row of each block is about the block itself.
constexpr size_t kCategoriesAt = 0x5C, kCategorySize = 58, kCategories = 256;
constexpr size_t kParentAt = 4, kNameAt = 14, kNameSize = 28, kBlocksAt = 44, kMostBlocks = 6;
constexpr size_t kBlockSize = 512, kRowSize = 32, kRowsInBlock = kBlockSize / kRowSize;
constexpr size_t kKeyAt = 1, kKeySize = 27, kValueAt = 28, kRowOfTextAt = 31;
constexpr uint16_t kNone = 0xFFFF;
enum RowType : uint8_t { kNumber = 2, kText = 3 };

template <typename T>
T read(std::span<const uint8_t> data, size_t at) {
    T value = 0;
    if (at + sizeof(T) > data.size()) return value;
    for (size_t i = 0; i < sizeof(T); ++i) value = static_cast<T>(value | static_cast<T>(data[at + i]) << (8 * i));
    return value;
}

std::string_view text(std::span<const uint8_t> data, size_t at, size_t most) {
    if (at >= data.size()) return {};
    const auto part = data.subspan(at, std::min(most, data.size() - at));
    const auto end = std::find(part.begin(), part.end(), uint8_t{0});
    return {reinterpret_cast<const char*>(part.data()), static_cast<size_t>(end - part.begin())};
}

class Registry {
public:
    Registry(std::span<const uint8_t> categories, std::span<const uint8_t> values) : categories_(categories), values_(values) {}

    std::optional<uint32_t> number(std::initializer_list<std::string_view> path, std::string_view key) const {
        const auto rows = rows_of(path);
        const auto row = find(rows, key, kNumber);
        if (!row) return std::nullopt;
        return read<uint32_t>(values_, *row + kValueAt);
    }

    std::optional<std::string> words(std::initializer_list<std::string_view> path, std::string_view key) const {
        const auto rows = rows_of(path);
        const auto row = find(rows, key, kText);
        if (!row) return std::nullopt;
        const size_t first = values_[*row + kRowOfTextAt], length = read<uint16_t>(values_, *row + kValueAt);
        std::string out;
        for (size_t i = first; i < rows.size() && out.size() < length; ++i) { // the text goes on in the next rows
            for (size_t j = 0; j < kRowSize && out.size() < length; ++j) out += static_cast<char>(values_[rows[i] + j]);
        }
        out.resize(std::min(out.find('\0'), out.size()));
        return out;
    }

private:
    /// Where all rows of a category are. Empty when there is no such category.
    std::vector<size_t> rows_of(std::initializer_list<std::string_view> path) const {
        uint16_t place = kNone;
        for (const auto name : path) {
            const uint16_t parent = place;
            place = kNone;
            for (uint16_t i = 0; i < kCategories && place == kNone; ++i) {
                const size_t at = kCategoriesAt + i * kCategorySize;
                if (text(categories_, at + kNameAt, kNameSize) == name && read<uint16_t>(categories_, at + kParentAt) == parent) place = i;
            }
            if (place == kNone) return {};
        }
        std::vector<size_t> out;
        for (size_t i = 0; i < kMostBlocks; ++i) {
            const auto block = read<uint16_t>(categories_, kCategoriesAt + place * kCategorySize + kBlocksAt + 2 * i);
            if (block == kNone || (block + size_t{1}) * kBlockSize > values_.size()) break;
            for (size_t row = 0; row < kRowsInBlock; ++row) out.push_back(block * kBlockSize + row * kRowSize);
        }
        return out;
    }

    std::optional<size_t> find(const std::vector<size_t>& rows, std::string_view key, RowType type) const {
        const auto it = std::find_if(rows.begin(), rows.end(), [&](size_t row) { return values_[row] == type && text(values_, row + kKeyAt, kKeySize) == key; });
        if (it == rows.end()) return std::nullopt;
        return *it;
    }

    std::span<const uint8_t> categories_, values_;
};

} // namespace

SystemSettings read_system_settings(std::span<const uint8_t> categories, std::span<const uint8_t> values) {
    const Registry registry(categories, values);
    SystemSettings out;
    out.nickname = registry.words({"CONFIG", "SYSTEM"}, "owner_name");
    out.language = registry.number({"CONFIG", "SYSTEM", "XMB"}, "language");
    out.confirm_button = registry.number({"CONFIG", "SYSTEM", "XMB"}, "button_assign");
    out.wlan_power_save = registry.number({"CONFIG", "SYSTEM", "POWER_SAVING"}, "wlan_mode");
    out.adhoc_channel = registry.number({"CONFIG", "NETWORK", "ADHOC"}, "channel");
    out.date_format = registry.number({"CONFIG", "DATE"}, "date_format");
    out.time_format = registry.number({"CONFIG", "DATE"}, "time_format");
    out.time_zone = registry.number({"CONFIG", "DATE"}, "time_zone_offset");
    out.summer_time = registry.number({"CONFIG", "DATE"}, "summer_time");
    return out;
}

} // namespace anypsp::loader
