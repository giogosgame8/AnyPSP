#include "libs/prx/sceIo/disc_image.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include <zlib.h>

namespace anypsp::prx {
namespace {

uint32_t le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool same_name(const std::string& a, const std::string& b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return lower(x) == lower(y); });
}

constexpr size_t kRecordSize = 33; // of a directory record without its name

DiscImage::Entry parse_record(const uint8_t* record) {
    DiscImage::Entry entry;
    entry.sector = le32(record + 2);
    entry.size = le32(record + 10);
    std::copy_n(record + 18, entry.recorded.size(), entry.recorded.begin());
    entry.is_directory = (record[25] & 2u) != 0;
    entry.name.assign(reinterpret_cast<const char*>(record) + kRecordSize, record[32]);
    // Names may end in a version number.
    if (const auto version = entry.name.find(';'); version != std::string::npos) entry.name.resize(version);
    return entry;
}

} // namespace

DiscImage::DiscImage(const std::filesystem::path& path) : file_(path, std::ios::binary | std::ios::ate) {
    if (!file_) throw std::runtime_error("cannot open the disc image " + path.string());
    size_ = file_size_ = static_cast<uint64_t>(file_.tellg());
    std::array<uint8_t, 24> header{};
    if (file_size_ >= header.size()) read_file(0, header.data(), header.size());
    if (std::memcmp(header.data(), "CISO", 4) == 0) {
        size_ = le32(header.data() + 8) | (static_cast<uint64_t>(le32(header.data() + 12)) << 32);
        block_size_ = le32(header.data() + 16);
        index_shift_ = header[21];
        constexpr uint64_t kLargestDisc = 1ull << 33;
        if (header[20] > 1 || block_size_ < 512 || block_size_ > 0x100000 || size_ > kLargestDisc ||
            index_shift_ > 16) {
            throw std::runtime_error("unsupported compressed disc image " + path.string());
        }
        const uint64_t blocks = (size_ + block_size_ - 1) / block_size_;
        if (header.size() + (blocks + 1) * 4 > file_size_) {
            throw std::runtime_error("incomplete disc image " + path.string());
        }
        std::vector<uint8_t> raw((static_cast<size_t>(blocks) + 1) * 4);
        read_file(header.size(), raw.data(), raw.size());
        for (size_t i = 0; i < raw.size(); i += 4) index_.push_back(le32(raw.data() + i));
    }
    std::array<uint8_t, kSectorSize> volume{};
    if (read(16ull * kSectorSize, volume.data(), volume.size()) != volume.size() || volume[0] != 1 ||
        std::memcmp(volume.data() + 1, "CD001", 5) != 0) {
        throw std::runtime_error("not an ISO 9660 disc image: " + path.string());
    }
    root_ = parse_record(volume.data() + 156);
    root_.name.clear();
}

void DiscImage::read_file(uint64_t offset, uint8_t* out, size_t size) {
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset));
    if (!file_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(size))) {
        throw std::runtime_error("cannot read the disc image");
    }
}

void DiscImage::read_block(uint32_t index, std::vector<uint8_t>& out) {
    constexpr uint32_t kStored = 0x80000000u;
    const uint64_t start = static_cast<uint64_t>(index_[index] & ~kStored) << index_shift_;
    const uint64_t end = static_cast<uint64_t>(index_[index + 1] & ~kStored) << index_shift_;
    out.assign(block_size_, 0);
    if (end < start || start > file_size_) throw std::runtime_error("damaged disc image");
    if (index_[index] & kStored) {
        read_file(start, out.data(), static_cast<size_t>(std::min<uint64_t>(block_size_, file_size_ - start)));
        return;
    }
    const uint64_t last = std::min({end, file_size_, start + uint64_t{block_size_} * 2u});
    std::vector<uint8_t> packed(static_cast<size_t>(last - start));
    read_file(start, packed.data(), packed.size());
    z_stream stream{};
    if (inflateInit2(&stream, -15) != Z_OK) throw std::runtime_error("cannot unpack the disc image");
    stream.next_in = packed.data();
    stream.avail_in = static_cast<uInt>(packed.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    const int status = inflate(&stream, Z_FINISH);
    const bool complete = status == Z_STREAM_END || stream.avail_out == 0;
    inflateEnd(&stream);
    if (!complete) throw std::runtime_error("damaged disc image");
}

size_t DiscImage::read(uint64_t offset, uint8_t* out, size_t size) {
    if (offset >= size_) return 0;
    size = static_cast<size_t>(std::min<uint64_t>(size, size_ - offset));
    if (index_.empty()) {
        read_file(offset, out, size);
        return size;
    }
    for (size_t done = 0; done < size;) {
        const uint32_t block = static_cast<uint32_t>((offset + done) / block_size_);
        const size_t start = static_cast<size_t>((offset + done) % block_size_);
        if (block != cached_block_) {
            cached_block_ = UINT32_MAX;
            read_block(block, cache_);
            cached_block_ = block;
        }
        const size_t part = std::min(size - done, block_size_ - start);
        std::memcpy(out + done, cache_.data() + start, part);
        done += part;
    }
    return size;
}

const std::vector<DiscImage::Entry>& DiscImage::list(const Entry& directory) {
    if (const auto known = directories_.find(directory.sector); known != directories_.end()) return known->second;
    constexpr uint32_t kLargestDirectory = 16u << 20;
    std::vector<uint8_t> data(std::min(directory.size, kLargestDirectory));
    data.resize(read(static_cast<uint64_t>(directory.sector) * kSectorSize, data.data(), data.size()));
    std::vector<Entry> entries;
    for (size_t at = 0; at + kRecordSize < data.size();) {
        const size_t length = data[at];
        if (length == 0) { // records do not cross sectors
            at = (at / kSectorSize + 1) * kSectorSize;
            continue;
        }
        if (at + length > data.size() || kRecordSize + data[at + 32] > length) break;
        const bool self_or_parent = data[at + 32] == 1 && data[at + kRecordSize] <= 1;
        if (!self_or_parent) entries.push_back(parse_record(data.data() + at));
        at += length;
    }
    return directories_[directory.sector] = std::move(entries);
}

std::optional<DiscImage::Entry> DiscImage::find(const std::string& path) {
    Entry current = root_;
    for (size_t at = 0; at < path.size();) {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string name = path.substr(at, end - at);
        at = end + 1;
        if (name.empty()) continue;
        if (!current.is_directory) return std::nullopt;
        const auto& entries = list(current);
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [&](const Entry& entry) { return same_name(entry.name, name); });
        if (it == entries.end()) return std::nullopt;
        current = Entry(*it);
    }
    return current;
}

} // namespace anypsp::prx
