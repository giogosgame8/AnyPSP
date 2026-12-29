#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anypsp::loader {

/// The key/value file (`PARAM.SFO`) that describes a program or a save.
class ParamSfo {
public:
    /// Returns nothing when the data is damaged.
    static std::optional<ParamSfo> parse(std::span<const uint8_t> file);
    std::vector<uint8_t> serialize() const;

    std::string text(std::string_view key) const;
    std::vector<uint8_t> binary(std::string_view key) const;
    uint32_t number(std::string_view key) const; ///< 0 when it is missing

    /// `capacity` is the space that the file reserves for the value.
    void set_text(std::string_view key, std::string_view value, uint32_t capacity);
    void set_binary(std::string_view key, std::vector<uint8_t> value);
    void set_number(std::string_view key, uint32_t value);

private:
    enum class Format : uint16_t { Binary = 0x0004, Text = 0x0204, Number = 0x0404 };
    struct Value {
        Format format = Format::Binary;
        std::vector<uint8_t> data;
        uint32_t capacity = 0;
    };
    const Value* find(std::string_view key) const;

    std::map<std::string, Value, std::less<>> values_; // the file keeps its keys sorted
};

} // namespace anypsp::loader
