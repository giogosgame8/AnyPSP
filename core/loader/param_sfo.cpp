#include "loader/param_sfo.hpp"

#include <algorithm>

namespace anypsp::loader {
namespace {

constexpr uint32_t kMagic = 0x46535000u; // "\0PSF"
constexpr uint32_t kVersion = 0x00000101u;
constexpr size_t kHeaderSize = 20;
constexpr size_t kIndexSize = 16;

uint32_t get32(std::span<const uint8_t> b, size_t at) {
    return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (static_cast<uint32_t>(b[at + 3]) << 24);
}

void put16(std::vector<uint8_t>& b, uint32_t value) {
    b.push_back(static_cast<uint8_t>(value));
    b.push_back(static_cast<uint8_t>(value >> 8));
}

void put32(std::vector<uint8_t>& b, uint32_t value) {
    put16(b, value & 0xffffu);
    put16(b, value >> 16);
}

} // namespace

std::optional<ParamSfo> ParamSfo::parse(std::span<const uint8_t> file) {
    if (file.size() < kHeaderSize || get32(file, 0) != kMagic) return std::nullopt;
    const uint64_t keys = get32(file, 8);
    const uint64_t data = get32(file, 12);
    const uint64_t count = get32(file, 16);
    if (kHeaderSize + count * kIndexSize > file.size()) return std::nullopt;
    ParamSfo sfo;
    for (size_t i = 0; i < count; ++i) {
        const size_t index = kHeaderSize + i * kIndexSize;
        const uint32_t first = get32(file, index);
        const uint32_t size = get32(file, index + 4);
        const uint32_t capacity = get32(file, index + 8);
        const uint64_t key_at = keys + (first & 0xffffu);
        const uint64_t data_at = data + get32(file, index + 12);
        if (key_at >= file.size() || data_at > file.size() || size > file.size() - data_at) return std::nullopt;
        const auto key_begin = file.begin() + static_cast<ptrdiff_t>(key_at);
        const auto key_end = std::find(key_begin, file.end(), uint8_t{0});
        if (key_end == file.end()) return std::nullopt;
        const auto value = file.subspan(static_cast<size_t>(data_at), size);
        sfo.values_[std::string(key_begin, key_end)] = {static_cast<Format>(first >> 16),
                                                       {value.begin(), value.end()}, std::max(capacity, size)};
    }
    return sfo;
}

std::vector<uint8_t> ParamSfo::serialize() const {
    std::vector<uint8_t> index, keys, data;
    for (const auto& [key, value] : values_) {
        put16(index, static_cast<uint32_t>(keys.size()));
        put16(index, static_cast<uint32_t>(value.format));
        put32(index, static_cast<uint32_t>(value.data.size()));
        put32(index, value.capacity);
        put32(index, static_cast<uint32_t>(data.size()));
        keys.insert(keys.end(), key.begin(), key.end());
        keys.push_back(0);
        data.insert(data.end(), value.data.begin(), value.data.end());
        data.resize(data.size() + value.capacity - value.data.size());
        data.resize((data.size() + 3) & ~size_t{3});
    }
    keys.resize((keys.size() + 3) & ~size_t{3});

    std::vector<uint8_t> file;
    const size_t key_table = kHeaderSize + index.size();
    put32(file, kMagic);
    put32(file, kVersion);
    put32(file, static_cast<uint32_t>(key_table));
    put32(file, static_cast<uint32_t>(key_table + keys.size()));
    put32(file, static_cast<uint32_t>(values_.size()));
    for (const auto* part : {&index, &keys, &data}) file.insert(file.end(), part->begin(), part->end());
    return file;
}

const ParamSfo::Value* ParamSfo::find(std::string_view key) const {
    const auto it = values_.find(key);
    return it == values_.end() ? nullptr : &it->second;
}

std::string ParamSfo::text(std::string_view key) const {
    const Value* value = find(key);
    if (!value) return {};
    return {value->data.begin(), std::find(value->data.begin(), value->data.end(), uint8_t{0})};
}

std::vector<uint8_t> ParamSfo::binary(std::string_view key) const {
    const Value* value = find(key);
    return value ? value->data : std::vector<uint8_t>{};
}

uint32_t ParamSfo::number(std::string_view key) const {
    const Value* value = find(key);
    if (!value || value->format != Format::Number || value->data.size() < 4) return 0;
    return uint32_t{value->data[0]} | uint32_t{value->data[1]} << 8 | uint32_t{value->data[2]} << 16 |
           uint32_t{value->data[3]} << 24;
}

void ParamSfo::set_text(std::string_view key, std::string_view value, uint32_t capacity) {
    value = value.substr(0, capacity - 1);
    std::vector<uint8_t> data(value.begin(), value.end());
    data.push_back(0);
    values_[std::string(key)] = {Format::Text, std::move(data), capacity};
}

void ParamSfo::set_binary(std::string_view key, std::vector<uint8_t> value) {
    const auto capacity = static_cast<uint32_t>(value.size());
    values_[std::string(key)] = {Format::Binary, std::move(value), capacity};
}

void ParamSfo::set_number(std::string_view key, uint32_t value) {
    std::vector<uint8_t> data;
    put32(data, value);
    values_[std::string(key)] = {Format::Number, std::move(data), 4};
}

} // namespace anypsp::loader
