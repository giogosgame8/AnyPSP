#include "loader/start_list.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string_view>

namespace anypsp::loader {

std::vector<std::string> read_start_list(std::span<const uint8_t> file, uint32_t mode) {
    constexpr uint32_t kSignature = 0x0F803001u;
    constexpr uint32_t kSignatureAt = 0, kModulesAt = 0x20, kCountAt = 0x24, kNamesAt = 0x30, kHeaderSize = 0x40;
    constexpr uint32_t kEntrySize = 0x20, kFlagsAt = 8, kProgram = 0x00040000u;
    const auto word = [&](size_t at) {
        uint32_t value = 0;
        if (at + sizeof(value) <= file.size()) std::memcpy(&value, file.data() + at, sizeof(value));
        return value;
    };
    std::vector<std::string> out;
    if (file.size() < kHeaderSize || word(kSignatureAt) != kSignature) return out;
    const size_t modules = word(kModulesAt), names = word(kNamesAt);
    const size_t count = std::min<size_t>(word(kCountAt), file.size() / kEntrySize);
    for (size_t i = 0; i < count; ++i) {
        const size_t entry = modules + i * kEntrySize, name = names + word(entry);
        const uint32_t flags = word(entry + kFlagsAt);
        if (entry + kEntrySize > file.size() || name >= file.size()) return {};
        if ((flags & mode) == 0 || (flags & kProgram) != 0) continue;
        const auto end = std::find(file.begin() + static_cast<std::ptrdiff_t>(name), file.end(), uint8_t{0});
        out.emplace_back(file.begin() + static_cast<std::ptrdiff_t>(name), end);
    }
    return out;
}

std::vector<std::string> menu_modules(std::span<const uint8_t> file) {
    constexpr std::string_view kOfMenu = "/vsh/module/", kDrivers[] = {"/kd/registry.prx", "/kd/vshbridge.prx"};
    auto out = read_start_list(file, kMenuMode);
    std::erase_if(out, [&](const std::string& name) { return !name.starts_with(kOfMenu) && std::ranges::find(kDrivers, name) == std::end(kDrivers); });
    return out;
}

} // namespace anypsp::loader
