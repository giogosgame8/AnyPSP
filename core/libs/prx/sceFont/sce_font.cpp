#include "font/outline_font.hpp"
#include "font/pgf_font.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceFont/font_styles.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

using font::Glyph;

constexpr uint32_t kOutOfMemory = 0x80460001u;
constexpr uint32_t kInvalidLibrary = 0x80460002u;
constexpr uint32_t kInvalidParameter = 0x80460003u;
constexpr uint32_t kCannotOpen = 0x80460005u;
constexpr uint32_t kTooManyOpen = 0x80460009u;

/// The library's data is in memory that the program provides, and some programs look into it.
/// The library trusts it completely: even one that was given back still works for many calls.
namespace lib {
enum : uint32_t {
    kUserData = 0, kNumFonts = 4, kAlloc = 12, kFree = 16, kOpen = 20, kClose = 24, kRead = 28, kSeek = 32,
    kParams = 44, // size of the program's parameters
    kFonts = 44, kFontData = 48, kHRes = 56, kVRes = 60, kFontCount = 64, kFontList = 68, kAltCharacter = 72,
    kSize = 76,
};
}
constexpr uint32_t kFontEntry = 76, kFontDataEntry = 560;
constexpr uint32_t kFontHeader = 0x188;
constexpr uint32_t kMaxFonts = 9;
constexpr float kDefaultResolution = 128.0f;
constexpr uint32_t kDefaultAltCharacter = '_';

struct OpenFont {
    std::string key; ///< tells which font it is
    std::unique_ptr<font::Font> font;
    FontStyle style;
    std::vector<uint32_t> memory; ///< taken from the program
    uint32_t users = 0;
    bool from_program = false; ///< the program reads the file
    uint32_t file = 0;
};

/// A closed font still works while another handle keeps the same font open.
struct Slot {
    bool open = false;
    std::weak_ptr<OpenFont> closed;
    std::shared_ptr<OpenFont> font;
    std::shared_ptr<OpenFont> get() const { return font ? font : closed.lock(); }
};

struct Library {
    uint32_t fonts = 0, font_data = 0, list = 0;
    std::vector<Slot> slots;
};

std::map<uint32_t, Library> g_libraries;

float read_float(GuestMemory& mem, uint32_t address) { return std::bit_cast<float>(mem.read_u32(address)); }
void write_float(GuestMemory& mem, uint32_t address, float value) { mem.write_u32(address, std::bit_cast<uint32_t>(value)); }

/// Runs a call. Memory that is not there counts as a wrong parameter.
template <typename Body>
void guarded(CpuContext* ctx, Body&& body) {
    try {
        ctx->r[2] = ctx->mem ? body(*ctx->mem) : kInvalidParameter;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kInvalidParameter;
    }
}

/// The PSP reads its flash memory or a file here, so other threads run.
void wait_for_file(CpuContext* ctx) {
    constexpr uint64_t kTime = 200; // microseconds, not measured
    if (guest_wait_error() == 0) guest_wait_until(ctx, host_now_us() + kTime);
}

/// The same for calls that return something else and store their error at `error_address`.
template <typename Body>
void guarded_with_error(CpuContext* ctx, uint32_t error_address, uint32_t failed, Body&& body) {
    uint32_t error = 0, result = failed;
    try {
        if (ctx->mem) result = body(*ctx->mem, error);
        else error = kInvalidParameter;
    } catch (const MemoryAccessError&) {
        error = kInvalidParameter;
    }
    if (error) result = failed;
    try {
        if (ctx->mem && error_address) ctx->mem->write_u32(error_address, error);
    } catch (const MemoryAccessError&) {
    }
    ctx->r[2] = result;
}

uint32_t allocate(CpuContext* ctx, uint32_t library, uint32_t size) {
    const uint32_t user = ctx->mem->read_u32(library + lib::kUserData), function = ctx->mem->read_u32(library + lib::kAlloc);
    return call_guest_function(ctx, function, {user, size}).first;
}

void release(CpuContext* ctx, uint32_t user, uint32_t function, uint32_t address) {
    if (address) call_guest_function(ctx, function, {user, address});
}

std::string read_text(GuestMemory& mem, uint32_t address, uint32_t limit) {
    std::string text;
    for (uint32_t i = 0; i < limit; ++i) {
        const uint8_t c = mem.read_u8(address + i);
        if (!c) break;
        text += static_cast<char>(c);
    }
    return text;
}

FontStyle read_style(GuestMemory& mem, uint32_t at) {
    FontStyle style;
    float* const sizes[] = {&style.h, &style.v, &style.h_res, &style.v_res, &style.weight};
    for (uint32_t i = 0; i < 5; ++i) *sizes[i] = read_float(mem, at + i * 4);
    uint16_t* const kinds[] = {&style.family,   &style.style,  &style.style_sub,
                               &style.language, &style.region, &style.country};
    for (uint32_t i = 0; i < 6; ++i) *kinds[i] = mem.read_u16(at + 20 + i * 2);
    style.name = read_text(mem, at + 32, 64);
    style.file = read_text(mem, at + 96, 64);
    style.attributes = mem.read_u32(at + 160);
    style.expire = mem.read_u32(at + 164);
    return style;
}

void write_style(GuestMemory& mem, uint32_t at, const FontStyle& style) {
    const float sizes[] = {style.h, style.v, style.h_res, style.v_res, style.weight};
    for (uint32_t i = 0; i < 5; ++i) write_float(mem, at + i * 4, sizes[i]);
    const uint16_t kinds[] = {style.family, style.style, style.style_sub, style.language, style.region, style.country};
    for (uint32_t i = 0; i < 6; ++i) mem.write_u16(at + 20 + i * 2, kinds[i]);
    const auto write_text = [&](uint32_t to, const std::string& text) {
        for (uint32_t i = 0; i < 64; ++i) mem.write_u8(to + i, i < text.size() && i < 63 ? static_cast<uint8_t>(text[i]) : 0);
    };
    write_text(at + 32, style.name);
    write_text(at + 96, style.file);
    mem.write_u32(at + 160, style.attributes);
    mem.write_u32(at + 164, style.expire);
}

void sceFontNewLib(CpuContext* ctx) {
    const uint32_t params = ctx->r[4];
    guarded_with_error(ctx, ctx->r[5], 0, [&](GuestMemory& mem, uint32_t& error) -> uint32_t {
        const uint32_t user = mem.read_u32(params + lib::kUserData);
        const uint32_t alloc = mem.read_u32(params + lib::kAlloc), free = mem.read_u32(params + lib::kFree);
        if (!alloc || !free) { error = kInvalidParameter; return 0; }
        const uint32_t count = std::min(mem.read_u32(params + lib::kNumFonts), kMaxFonts);
        const uint32_t sizes[] = {lib::kSize, count * kFontEntry, count * kFontDataEntry, kSystemFonts * FontStyle::kSize};
        uint32_t parts[4] = {};
        for (uint32_t i = 0; i < 4; ++i) {
            if (sizes[i] == 0) continue;
            parts[i] = call_guest_function(ctx, alloc, {user, sizes[i]}).first;
            if (parts[i]) continue;
            while (i-- > 0) release(ctx, user, free, parts[i]);
            error = kOutOfMemory;
            return 0;
        }
        const uint32_t library = parts[0];
        for (uint32_t i = 0; i < lib::kParams; i += 4) mem.write_u32(library + i, mem.read_u32(params + i));
        for (uint32_t i = lib::kParams; i < lib::kSize; i += 4) mem.write_u32(library + i, 0);
        mem.write_u32(library + lib::kNumFonts, count);
        mem.write_u32(library + lib::kFonts, parts[1]);
        mem.write_u32(library + lib::kFontData, parts[2]);
        write_float(mem, library + lib::kHRes, kDefaultResolution);
        write_float(mem, library + lib::kVRes, kDefaultResolution);
        mem.write_u32(library + lib::kFontCount, kSystemFonts);
        mem.write_u32(library + lib::kFontList, parts[3]);
        mem.write_u16(library + lib::kAltCharacter, kDefaultAltCharacter);
        for (uint32_t i = 0; i < kSystemFonts; ++i) write_style(mem, parts[3] + i * FontStyle::kSize, system_fonts()[i].style);
        wait_for_file(ctx);
        g_libraries[library] = {parts[1], parts[2], parts[3], std::vector<Slot>(count)};
        return library;
    });
}

void give_back(CpuContext* ctx, uint32_t library, OpenFont& font) {
    const uint32_t user = ctx->mem->read_u32(library + lib::kUserData), free = ctx->mem->read_u32(library + lib::kFree);
    for (auto it = font.memory.rbegin(); it != font.memory.rend(); ++it) release(ctx, user, free, *it);
    font.memory.clear();
}

/// Gives up one use of a font. The last one gives its memory back.
void close_font(CpuContext* ctx, uint32_t library, Slot& slot) {
    const auto font = std::move(slot.font);
    slot.font = nullptr;
    slot.closed = font;
    slot.open = false;
    if (!font || --font->users > 0) return;
    slot.closed.reset();
    auto& mem = *ctx->mem;
    if (font->from_program) {
        call_guest_function(ctx, mem.read_u32(library + lib::kClose), {mem.read_u32(library + lib::kUserData), font->file});
    }
    give_back(ctx, library, *font);
}

void sceFontDoneLib(CpuContext* ctx) {
    const uint32_t library = ctx->r[4];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        if (!library) return kInvalidLibrary;
        const auto it = g_libraries.find(library);
        if (it == g_libraries.end()) return 0;
        Library state = std::move(it->second);
        g_libraries.erase(it);
        for (auto& slot : state.slots) {
            if (slot.open) close_font(ctx, library, slot);
        }
        const uint32_t user = mem.read_u32(library + lib::kUserData), free = mem.read_u32(library + lib::kFree);
        mem.write_u32(library + lib::kFontCount, 0);
        for (const uint32_t part : {state.list, state.font_data, state.fonts, library}) release(ctx, user, free, part);
        return 0;
    });
}

struct Handle {
    uint32_t library = 0;
    Slot* slot = nullptr;
    std::shared_ptr<OpenFont> font;
};

Handle find_handle(uint32_t handle) {
    for (auto& [address, library] : g_libraries) {
        if (handle < library.fonts || (handle - library.fonts) % kFontEntry) continue;
        const uint32_t index = (handle - library.fonts) / kFontEntry;
        if (index >= library.slots.size()) continue;
        return {address, &library.slots[index], library.slots[index].get()};
    }
    return {};
}

/// Takes a free handle for a font. `load` opens it when no other handle has it open.
template <typename Load>
uint32_t open_font(uint32_t library, const std::string& key, uint32_t& error, Load&& load) {
    const auto state = g_libraries.find(library);
    if (state == g_libraries.end()) { error = kInvalidLibrary; return 0; }
    auto& slots = state->second.slots;
    const auto slot = std::find_if(slots.begin(), slots.end(), [](const Slot& s) { return !s.open; });
    if (slot == slots.end()) { error = kTooManyOpen; return 0; }
    const auto handle = state->second.fonts + static_cast<uint32_t>(slot - slots.begin()) * kFontEntry;
    std::shared_ptr<OpenFont> font;
    for (const auto& other : slots) {
        if (other.font && other.font->key == key) font = other.font;
    }
    slot->open = true; // the program's functions may let other threads run
    if (!font) {
        font = std::make_shared<OpenFont>();
        font->key = key;
        error = load(*font);
        if (error) {
            slot->open = false;
            slot->closed.reset();
            return 0;
        }
    }
    ++font->users;
    slot->font = std::move(font);
    return handle;
}

uint32_t take_memory(CpuContext* ctx, uint32_t library, OpenFont& font, std::initializer_list<uint32_t> sizes) {
    for (const uint32_t size : sizes) {
        const uint32_t address = allocate(ctx, library, size);
        if (!address) {
            give_back(ctx, library, font);
            return kOutOfMemory;
        }
        font.memory.push_back(address);
    }
    return 0;
}

constexpr uint32_t kWholeFile = 12; // extra memory for a font that is loaded completely

std::unique_ptr<font::Font> load_system_font(const SystemFont& info) {
    // The user's own copy of the PSP's fonts comes first.
    std::vector<uint8_t> file;
    if (vfs_read_file("flash0:/font/" + info.style.file, file) == 0) {
        if (auto own = font::PgfFont::open(std::move(file))) return own;
    }
    font::Look look;
    look.script = info.style.language == 1   ? font::Look::Script::Japanese
                  : info.style.language == 3 ? font::Look::Script::Korean
                                             : font::Look::Script::Latin;
    look.serif = info.style.family == 2;
    look.bold = info.style.style == 5 || info.style.style == 6 || info.style.style == 103;
    look.italic = info.style.style == 2 || info.style.style == 6;
    return std::make_unique<font::OutlineFont>(font::installed_fonts(look), info.metrics, info.style.h, info.style.h_res,
                                               info.glyph_count);
}

void sceFontOpen(CpuContext* ctx) {
    const uint32_t library = ctx->r[4], index = ctx->r[5];
    guarded_with_error(ctx, ctx->r[7], 0, [&](GuestMemory&, uint32_t& error) -> uint32_t {
        if (!library) { error = kInvalidLibrary; return 0; }
        if (index >= kSystemFonts) { error = kInvalidParameter; return 0; }
        return open_font(library, "#" + std::to_string(index), error, [&](OpenFont& font) {
            const auto& info = system_fonts()[index];
            font.style = info.style;
            font.font = load_system_font(info);
            wait_for_file(ctx);
            return take_memory(ctx, library, font, {info.table_bytes});
        });
    });
}

FontStyle style_of_file(const font::Font& font) {
    FontStyle style;
    style.h = style.v = font.point_size();
    style.h_res = style.v_res = font.resolution();
    return style;
}

/// Reads through the functions of the program, with the same calls as on the PSP.
class ProgramFile {
public:
    /// Tables are read into memory that `font` keeps. Without it, only for a moment.
    ProgramFile(CpuContext* ctx, uint32_t library, uint32_t file, uint32_t scratch, OpenFont* font = nullptr)
        : m_ctx(ctx), m_library(library), m_file(file), m_scratch(scratch), m_font(font) {}

    bool read(uint32_t position, uint32_t size, uint32_t count, uint8_t* to) {
        constexpr uint32_t kPair = 8;
        const bool tables = size == kPair && m_last_size != kPair;
        if (position != m_position || tables || (size != kPair && m_last_size == kPair)) {
            if (!seek(position) || (tables && !seek(position))) return false;
        }
        m_last_size = size;
        const uint32_t bytes = size * count;
        auto& mem = *m_ctx->mem;
        const bool table = m_font && position >= kFontHeader, small = !table && bytes <= kFontDataEntry;
        const uint32_t buffer = small ? m_scratch : allocate(m_ctx, m_library, bytes);
        if (!buffer) return false;
        if (table) m_font->memory.push_back(buffer);
        const uint32_t stack = m_ctx->r[29];
        m_ctx->r[29] -= 16;
        const uint32_t error = m_ctx->r[29];
        mem.write_u32(error, 0);
        const uint32_t done = call_guest_function(m_ctx, mem.read_u32(m_library + lib::kRead),
                                                  {mem.read_u32(m_library), m_file, buffer, size, count, error}).first;
        const bool good = mem.read_u32(error) == 0 && done == count;
        m_ctx->r[29] = stack;
        if (good) mem.read_block(buffer, to, bytes);
        if (!table && !small) release(m_ctx, mem.read_u32(m_library), mem.read_u32(m_library + lib::kFree), buffer);
        m_position = position + bytes;
        return good;
    }

private:
    bool seek(uint32_t position) {
        auto& mem = *m_ctx->mem;
        return call_guest_function(m_ctx, mem.read_u32(m_library + lib::kSeek), {mem.read_u32(m_library), m_file, position}).first == 0;
    }

    CpuContext* m_ctx;
    uint32_t m_library, m_file, m_scratch;
    OpenFont* m_font;
    uint32_t m_position = ~0u, m_last_size = 0;
};

font::PgfFont::Reader program_reader(ProgramFile file) {
    return [file](uint32_t position, uint32_t size, uint32_t count, uint8_t* to) mutable {
        return file.read(position, size, count, to);
    };
}

void sceFontOpenUserFile(CpuContext* ctx) {
    const uint32_t library = ctx->r[4], name_address = ctx->r[5], mode = ctx->r[6];
    guarded_with_error(ctx, ctx->r[7], 0, [&](GuestMemory& mem, uint32_t& error) -> uint32_t {
        if (!library) { error = kInvalidLibrary; return 0; }
        const bool whole = mode == 1;
        bool can_read = true;
        for (const uint32_t function : {lib::kOpen, lib::kClose, lib::kRead, lib::kSeek}) {
            can_read = can_read && mem.read_u32(library + function) != 0;
        }
        if (!name_address || (!whole && !can_read)) { error = kInvalidParameter; return 0; }
        const std::string name = mem.read_cstr(name_address);
        return open_font(library, name, error, [&](OpenFont& font) -> uint32_t {
            if (whole) {
                std::vector<uint8_t> file;
                wait_for_file(ctx);
                if (vfs_read_file(name, file) != 0) return kCannotOpen;
                const auto size = static_cast<uint32_t>(file.size());
                font.font = font::PgfFont::open(std::move(file));
                if (!font.font) return kCannotOpen;
                font.style = style_of_file(*font.font);
                return take_memory(ctx, library, font, {kWholeFile, size});
            }
            const uint32_t user = mem.read_u32(library + lib::kUserData);
            const uint32_t stack = ctx->r[29];
            ctx->r[29] -= 16;
            const uint32_t result = ctx->r[29];
            mem.write_u32(result, 0);
            font.file = call_guest_function(ctx, mem.read_u32(library + lib::kOpen), {user, name_address, result}).first;
            const bool opened = mem.read_u32(result) == 0;
            ctx->r[29] = stack;
            if (!opened) return kCannotOpen;
            const uint32_t scratch = mem.read_u32(library + lib::kFontData);
            auto pgf = font::PgfFont::open(program_reader({ctx, library, font.file, scratch, &font}));
            if (!pgf) {
                call_guest_function(ctx, mem.read_u32(library + lib::kClose), {user, font.file});
                give_back(ctx, library, font);
                return kCannotOpen;
            }
            font.from_program = true;
            font.style = style_of_file(*pgf);
            font.font = std::move(pgf);
            return 0;
        });
    });
}

void sceFontOpenUserMemory(CpuContext* ctx) {
    const uint32_t library = ctx->r[4], address = ctx->r[5], size = ctx->r[6];
    guarded_with_error(ctx, ctx->r[7], 0, [&](GuestMemory& mem, uint32_t& error) -> uint32_t {
        if (!library) { error = kInvalidLibrary; return 0; }
        if (!address || !size) { error = kInvalidParameter; return 0; }
        return open_font(library, "@" + std::to_string(address), error, [&](OpenFont& font) -> uint32_t {
            // The size can be wrong. The font stays in the program's memory, so read it from there.
            GuestMemory* memory = &mem;
            font.font = font::PgfFont::open([memory, address](uint32_t position, uint32_t item, uint32_t count, uint8_t* to) {
                try {
                    memory->read_block(address + position, to, size_t{item} * count);
                    return true;
                } catch (const MemoryAccessError&) {
                    return false;
                }
            });
            if (!font.font) return kInvalidParameter;
            font.style = style_of_file(*font.font);
            return take_memory(ctx, library, font, {kWholeFile});
        });
    });
}

void sceFontClose(CpuContext* ctx) {
    guarded(ctx, [&](GuestMemory&) -> uint32_t {
        const auto handle = find_handle(ctx->r[4]);
        if (!handle.slot || !handle.slot->open) return kInvalidParameter;
        close_font(ctx, handle.library, *handle.slot);
        return 0;
    });
}

/// Characters stay in memory here, so there is nothing to throw away.
void sceFontFlush(CpuContext* ctx) { ctx->r[2] = find_handle(ctx->r[4]).font ? 0u : kInvalidParameter; }

void sceFontGetNumFontList(CpuContext* ctx) {
    const uint32_t library = ctx->r[4];
    guarded_with_error(ctx, ctx->r[5], 0, [&](GuestMemory& mem, uint32_t& error) -> uint32_t {
        if (!library) { error = kInvalidLibrary; return 0; }
        return mem.read_u32(library + lib::kFontCount);
    });
}

void sceFontGetFontList(CpuContext* ctx) {
    const uint32_t library = ctx->r[4], list = ctx->r[5];
    const auto wanted = static_cast<int32_t>(ctx->r[6]);
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        if (!library) return kInvalidLibrary;
        if (!list) return kInvalidParameter;
        wait_for_file(ctx);
        const int32_t count = std::min(wanted, static_cast<int32_t>(mem.read_u32(library + lib::kFontCount)));
        for (int32_t i = 0; i < count; ++i) {
            const auto index = static_cast<uint32_t>(i);
            write_style(mem, list + index * FontStyle::kSize, system_fonts()[index % kSystemFonts].style);
        }
        return 0;
    });
}

void sceFontGetFontInfoByIndexNumber(CpuContext* ctx) {
    const uint32_t library = ctx->r[4], to = ctx->r[5], index = ctx->r[6];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        if (!library) return kInvalidLibrary;
        if (!to || index >= std::min(mem.read_u32(library + lib::kFontCount), kSystemFonts)) return kInvalidParameter;
        write_style(mem, to, system_fonts()[index].style);
        return 0;
    });
}

void find_for_program(CpuContext* ctx, bool exact) {
    const uint32_t library = ctx->r[4], wanted = ctx->r[5];
    guarded_with_error(ctx, ctx->r[6], 0, [&](GuestMemory& mem, uint32_t& error) -> uint32_t {
        if (!library) { error = kInvalidLibrary; return 0; }
        if (!wanted) { error = exact ? kInvalidParameter : kInvalidLibrary; return 0; }
        if (mem.read_u32(library + lib::kFontCount) == 0) return 0;
        const FontStyle style = read_style(mem, wanted);
        const float h_res = read_float(mem, library + lib::kHRes);
        return static_cast<uint32_t>(exact ? find_font(style, h_res) : find_optimum_font(style, h_res));
    });
}

void sceFontFindFont(CpuContext* ctx) { find_for_program(ctx, true); }
void sceFontFindOptimumFont(CpuContext* ctx) { find_for_program(ctx, false); }

void sceFontGetFontInfo(CpuContext* ctx) {
    const uint32_t to = ctx->r[5];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        const auto font = find_handle(ctx->r[4]).font;
        if (!font || !to) return kInvalidParameter;
        const auto& m = font->font->metrics();
        const int32_t sizes[] = {m.max_width,  m.max_height, m.max_ascender, m.max_descender, m.max_left,
                                 m.max_base,   m.min_center, m.max_top,      m.max_advance_x, m.max_advance_y};
        for (uint32_t i = 0; i < 10; ++i) {
            mem.write_u32(to + i * 4, static_cast<uint32_t>(sizes[i]));
            write_float(mem, to + 40 + i * 4, static_cast<float>(sizes[i]) / 64.0f);
        }
        mem.write_u16(to + 80, m.max_bitmap_width);
        mem.write_u16(to + 82, m.max_bitmap_height);
        mem.write_u32(to + 84, font->font->glyph_count());
        mem.write_u32(to + 88, 0);
        write_style(mem, to + 92, font->style);
        mem.write_u8(to + 92 + FontStyle::kSize, static_cast<uint8_t>(font->font->bits_per_pixel()));
        return 0;
    });
}

/// Finds a character, or the one that stands for all missing ones.
bool find_glyph(CpuContext* ctx, uint32_t handle, uint32_t code, bool shadow, Glyph& glyph) {
    const auto [library, slot, font] = find_handle(handle);
    if (!font) return false;
    if (font->from_program) {
        static_cast<font::PgfFont&>(*font->font).set_reader(
            program_reader({ctx, library, font->file, ctx->mem->read_u32(library + lib::kFontData)}));
    }
    using Result = font::Font::Result;
    Result result = font->font->find(code & 0xffffu, shadow, glyph);
    if (result == Result::Missing) result = font->font->find(ctx->mem->read_u16(library + lib::kAltCharacter), shadow, glyph);
    if (result != Result::Found) glyph = {};
    return true;
}

void char_info(CpuContext* ctx, bool shadow) {
    const uint32_t handle = ctx->r[4], code = ctx->r[5], to = ctx->r[6];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        Glyph g;
        if (!to || !find_glyph(ctx, handle, code, shadow, g)) return kInvalidParameter;
        const int32_t values[] = {
            static_cast<int32_t>(g.width), static_cast<int32_t>(g.height), g.left, g.top, g.metric_width, g.metric_height,
            g.bearing_hy, g.bearing_hy - g.metric_height, g.bearing_hx, g.bearing_hy, g.bearing_vx, g.bearing_vy,
            g.advance_h, g.advance_v,
        };
        for (uint32_t i = 0; i < std::size(values); ++i) mem.write_u32(to + i * 4, static_cast<uint32_t>(values[i]));
        mem.write_u16(to + 56, g.shadow_flags);
        mem.write_u16(to + 58, g.shadow_id);
        return 0;
    });
}

void sceFontGetCharInfo(CpuContext* ctx) { char_info(ctx, false); }
void sceFontGetShadowInfo(CpuContext* ctx) { char_info(ctx, true); }

void image_rect(CpuContext* ctx, bool shadow) {
    const uint32_t handle = ctx->r[4], code = ctx->r[5], to = ctx->r[6];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        Glyph g;
        if (!to || !find_glyph(ctx, handle, code, shadow, g)) return kInvalidParameter;
        mem.write_u16(to, static_cast<uint16_t>(g.width));
        mem.write_u16(to + 2, static_cast<uint16_t>(g.height));
        return 0;
    });
}

void sceFontGetCharImageRect(CpuContext* ctx) { image_rect(ctx, false); }
void sceFontGetShadowImageRect(CpuContext* ctx) { image_rect(ctx, true); }

struct Clip {
    int64_t left = 0, top = 0, right = 0, bottom = 0;
};

/// Adds a character to a picture. The PSP draws only in formats 0 (4 bits) and 2 (8 bits).
void draw(GuestMemory& mem, uint32_t image, const Glyph& glyph, const Clip& clip) {
    const uint32_t format = mem.read_u32(image);
    const auto x64 = static_cast<int32_t>(mem.read_u32(image + 4)), y64 = static_cast<int32_t>(mem.read_u32(image + 8));
    const uint32_t line = mem.read_u16(image + 16), buffer = mem.read_u32(image + 20);
    constexpr uint32_t kFormat4 = 0, kFormat8 = 2;
    if (format != kFormat4 && format != kFormat8) return;
    const bool small = format == kFormat4;
    const int64_t right = std::min<int64_t>(clip.right, mem.read_u16(image + 12));
    const int64_t bottom = std::min<int64_t>(clip.bottom, mem.read_u16(image + 14));
    // A part of a pixel to the right spreads each column over two. A part downwards is ignored.
    const uint32_t part = static_cast<uint32_t>(x64) & 63u, most = small ? 15u : 255u;
    for (uint32_t row = 0; row < glyph.height; ++row) {
        const int64_t y = int64_t{y64 >> 6} + row;
        if (y < clip.top || y >= bottom) continue;
        uint32_t before = 0;
        for (uint32_t column = 0; column <= glyph.width; ++column) {
            const uint32_t own = column < glyph.width ? glyph.pixels[size_t{row} * glyph.width + column] * (small ? 1u : 17u) : 0u;
            const uint32_t value = before * part / 64u + own - own * part / 64u;
            before = own;
            const int64_t x = int64_t{x64 >> 6} + column;
            if (value == 0 || x < clip.left || x >= right) continue;
            const uint32_t at = buffer + static_cast<uint32_t>(y) * line + static_cast<uint32_t>(small ? x / 2 : x);
            const uint32_t old = mem.read_u8(at);
            if (small) {
                const uint32_t shift = x % 2 ? 4u : 0u;
                const uint32_t sum = std::min(most, ((old >> shift) & 15u) + value);
                mem.write_u8(at, static_cast<uint8_t>((old & ~(15u << shift)) | (sum << shift)));
            } else {
                mem.write_u8(at, static_cast<uint8_t>(std::min(most, old + value)));
            }
        }
    }
}

void glyph_image(CpuContext* ctx, bool shadow, const Clip& clip) {
    const uint32_t handle = ctx->r[4], code = ctx->r[5], image = ctx->r[6];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        Glyph glyph;
        if (!image || !find_glyph(ctx, handle, code, shadow, glyph)) return kInvalidParameter;
        draw(mem, image, glyph, clip);
        return 0;
    });
}

constexpr Clip kEverything{0, 0, INT32_MAX, INT32_MAX};

/// The part of the picture that may change: $a3 and $t0 to $t2. Negative sizes have no limit.
Clip read_clip(const CpuContext* ctx) {
    const auto x = static_cast<int32_t>(ctx->r[7]), y = static_cast<int32_t>(ctx->r[8]);
    return {std::max(x, 0), std::max(y, 0), int64_t{x} + ctx->r[9], int64_t{y} + ctx->r[10]};
}

void sceFontGetCharGlyphImage(CpuContext* ctx) { glyph_image(ctx, false, kEverything); }
void sceFontGetCharGlyphImage_Clip(CpuContext* ctx) { glyph_image(ctx, false, read_clip(ctx)); }
void sceFontGetShadowGlyphImage(CpuContext* ctx) { glyph_image(ctx, true, kEverything); }
void sceFontGetShadowGlyphImage_Clip(CpuContext* ctx) { glyph_image(ctx, true, read_clip(ctx)); }

void sceFontSetAltCharacterCode(CpuContext* ctx) {
    const uint32_t library = ctx->r[4], code = ctx->r[5];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        if (!library) return kInvalidLibrary;
        mem.write_u16(library + lib::kAltCharacter, static_cast<uint16_t>(code));
        return 0;
    });
}

void sceFontSetResolution(CpuContext* ctx) {
    const uint32_t library = ctx->r[4];
    guarded(ctx, [&](GuestMemory& mem) -> uint32_t {
        if (!library) return kInvalidLibrary;
        if (!(ctx->f[12] > 0.0f) || !(ctx->f[13] > 0.0f)) return kInvalidParameter;
        write_float(mem, library + lib::kHRes, ctx->f[12]);
        write_float(mem, library + lib::kVRes, ctx->f[13]);
        return 0;
    });
}

/// Converts $f12 between points and pixels. The result is in $f0.
void convert(CpuContext* ctx, uint32_t resolution, bool to_points) {
    constexpr float kPointsPerInch = 72.0f;
    const uint32_t library = ctx->r[4];
    const float value = ctx->f[12];
    float result = 0.0f;
    guarded_with_error(ctx, ctx->r[5], 0, [&](GuestMemory& mem, uint32_t& error) -> uint32_t {
        if (!library) { error = kInvalidLibrary; return 0; }
        const float dots = read_float(mem, library + resolution);
        result = to_points ? value * kPointsPerInch / dots : value * dots / kPointsPerInch;
        return 0;
    });
    ctx->f[0] = result;
}

void sceFontPixelToPointH(CpuContext* ctx) { convert(ctx, lib::kHRes, true); }
void sceFontPixelToPointV(CpuContext* ctx) { convert(ctx, lib::kVRes, true); }
void sceFontPointToPixelH(CpuContext* ctx) { convert(ctx, lib::kHRes, false); }
void sceFontPointToPixelV(CpuContext* ctx) { convert(ctx, lib::kVRes, false); }

} // namespace

void register_sce_font(nid::NidRegistry& reg) {
    reg.register_by_name("sceLibFont", "sceFontNewLib", &sceFontNewLib, true);
    reg.register_by_name("sceLibFont", "sceFontDoneLib", &sceFontDoneLib, true);
    reg.register_by_name("sceLibFont", "sceFontOpen", &sceFontOpen, true);
    reg.register_by_name("sceLibFont", "sceFontOpenUserFile", &sceFontOpenUserFile, true);
    reg.register_by_name("sceLibFont", "sceFontOpenUserMemory", &sceFontOpenUserMemory, true);
    reg.register_by_name("sceLibFont", "sceFontClose", &sceFontClose, true);
    reg.register_by_name("sceLibFont", "sceFontFlush", &sceFontFlush, true);
    reg.register_by_name("sceLibFont", "sceFontGetNumFontList", &sceFontGetNumFontList, true);
    reg.register_by_name("sceLibFont", "sceFontGetFontList", &sceFontGetFontList, true);
    reg.register_by_name("sceLibFont", "sceFontGetFontInfoByIndexNumber", &sceFontGetFontInfoByIndexNumber, true);
    reg.register_by_name("sceLibFont", "sceFontFindFont", &sceFontFindFont, true);
    reg.register_by_name("sceLibFont", "sceFontFindOptimumFont", &sceFontFindOptimumFont, true);
    reg.register_by_name("sceLibFont", "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_by_name("sceLibFont", "sceFontGetCharInfo", &sceFontGetCharInfo, true);
    reg.register_by_name("sceLibFont", "sceFontGetShadowInfo", &sceFontGetShadowInfo, true);
    reg.register_by_name("sceLibFont", "sceFontGetCharImageRect", &sceFontGetCharImageRect, true);
    reg.register_by_name("sceLibFont", "sceFontGetShadowImageRect", &sceFontGetShadowImageRect, true);
    reg.register_by_name("sceLibFont", "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage, true);
    reg.register_by_name("sceLibFont", "sceFontGetCharGlyphImage_Clip", &sceFontGetCharGlyphImage_Clip, true);
    reg.register_by_name("sceLibFont", "sceFontGetShadowGlyphImage", &sceFontGetShadowGlyphImage, true);
    reg.register_by_name("sceLibFont", "sceFontGetShadowGlyphImage_Clip", &sceFontGetShadowGlyphImage_Clip, true);
    reg.register_by_name("sceLibFont", "sceFontSetAltCharacterCode", &sceFontSetAltCharacterCode, true);
    reg.register_by_name("sceLibFont", "sceFontSetResolution", &sceFontSetResolution, true);
    reg.register_by_name("sceLibFont", "sceFontPixelToPointH", &sceFontPixelToPointH, true);
    reg.register_by_name("sceLibFont", "sceFontPixelToPointV", &sceFontPixelToPointV, true);
    reg.register_by_name("sceLibFont", "sceFontPointToPixelH", &sceFontPointToPixelH, true);
    reg.register_by_name("sceLibFont", "sceFontPointToPixelV", &sceFontPointToPixelV, true);

    reg.register_by_name("sceLibFttt", "sceFontNewLib", &sceFontNewLib, true);
    reg.register_by_name("sceLibFttt", "sceFontDoneLib", &sceFontDoneLib, true);
    reg.register_by_name("sceLibFttt", "sceFontOpen", &sceFontOpen, true);
    reg.register_by_name("sceLibFttt", "sceFontOpenUserFile", &sceFontOpenUserFile, true);
    reg.register_by_name("sceLibFttt", "sceFontOpenUserMemory", &sceFontOpenUserMemory, true);
    reg.register_by_name("sceLibFttt", "sceFontClose", &sceFontClose, true);
    reg.register_by_name("sceLibFttt", "sceFontFlush", &sceFontFlush, true);
    reg.register_by_name("sceLibFttt", "sceFontGetNumFontList", &sceFontGetNumFontList, true);
    reg.register_by_name("sceLibFttt", "sceFontGetFontList", &sceFontGetFontList, true);
    reg.register_by_name("sceLibFttt", "sceFontGetFontInfoByIndexNumber", &sceFontGetFontInfoByIndexNumber, true);
    reg.register_by_name("sceLibFttt", "sceFontFindFont", &sceFontFindFont, true);
    reg.register_by_name("sceLibFttt", "sceFontFindOptimumFont", &sceFontFindOptimumFont, true);
    reg.register_by_name("sceLibFttt", "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_by_name("sceLibFttt", "sceFontGetCharInfo", &sceFontGetCharInfo, true);
    reg.register_by_name("sceLibFttt", "sceFontGetShadowInfo", &sceFontGetShadowInfo, true);
    reg.register_by_name("sceLibFttt", "sceFontGetCharImageRect", &sceFontGetCharImageRect, true);
    reg.register_by_name("sceLibFttt", "sceFontGetShadowImageRect", &sceFontGetShadowImageRect, true);
    reg.register_by_name("sceLibFttt", "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage, true);
    reg.register_by_name("sceLibFttt", "sceFontGetCharGlyphImage_Clip", &sceFontGetCharGlyphImage_Clip, true);
    reg.register_by_name("sceLibFttt", "sceFontGetShadowGlyphImage", &sceFontGetShadowGlyphImage, true);
    reg.register_by_name("sceLibFttt", "sceFontGetShadowGlyphImage_Clip", &sceFontGetShadowGlyphImage_Clip, true);
    reg.register_by_name("sceLibFttt", "sceFontSetAltCharacterCode", &sceFontSetAltCharacterCode, true);
    reg.register_by_name("sceLibFttt", "sceFontSetResolution", &sceFontSetResolution, true);
    reg.register_by_name("sceLibFttt", "sceFontPixelToPointH", &sceFontPixelToPointH, true);
    reg.register_by_name("sceLibFttt", "sceFontPixelToPointV", &sceFontPixelToPointV, true);
    reg.register_by_name("sceLibFttt", "sceFontPointToPixelH", &sceFontPointToPixelH, true);
    reg.register_by_name("sceLibFttt", "sceFontPointToPixelV", &sceFontPointToPixelV, true);

    reg.register_by_name("sceFont", "sceFontNewLib", &sceFontNewLib, true);
    reg.register_by_name("sceFont", "sceFontDoneLib", &sceFontDoneLib, true);
    reg.register_by_name("sceFont", "sceFontOpen", &sceFontOpen, true);
    reg.register_by_name("sceFont", "sceFontOpenUserFile", &sceFontOpenUserFile, true);
    reg.register_by_name("sceFont", "sceFontOpenUserMemory", &sceFontOpenUserMemory, true);
    reg.register_by_name("sceFont", "sceFontClose", &sceFontClose, true);
    reg.register_by_name("sceFont", "sceFontFlush", &sceFontFlush, true);
    reg.register_by_name("sceFont", "sceFontGetNumFontList", &sceFontGetNumFontList, true);
    reg.register_by_name("sceFont", "sceFontGetFontList", &sceFontGetFontList, true);
    reg.register_by_name("sceFont", "sceFontGetFontInfoByIndexNumber", &sceFontGetFontInfoByIndexNumber, true);
    reg.register_by_name("sceFont", "sceFontFindFont", &sceFontFindFont, true);
    reg.register_by_name("sceFont", "sceFontFindOptimumFont", &sceFontFindOptimumFont, true);
    reg.register_by_name("sceFont", "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_by_name("sceFont", "sceFontGetCharInfo", &sceFontGetCharInfo, true);
    reg.register_by_name("sceFont", "sceFontGetShadowInfo", &sceFontGetShadowInfo, true);
    reg.register_by_name("sceFont", "sceFontGetCharImageRect", &sceFontGetCharImageRect, true);
    reg.register_by_name("sceFont", "sceFontGetShadowImageRect", &sceFontGetShadowImageRect, true);
    reg.register_by_name("sceFont", "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage, true);
    reg.register_by_name("sceFont", "sceFontGetCharGlyphImage_Clip", &sceFontGetCharGlyphImage_Clip, true);
    reg.register_by_name("sceFont", "sceFontGetShadowGlyphImage", &sceFontGetShadowGlyphImage, true);
    reg.register_by_name("sceFont", "sceFontGetShadowGlyphImage_Clip", &sceFontGetShadowGlyphImage_Clip, true);
    reg.register_by_name("sceFont", "sceFontSetAltCharacterCode", &sceFontSetAltCharacterCode, true);
    reg.register_by_name("sceFont", "sceFontSetResolution", &sceFontSetResolution, true);
    reg.register_by_name("sceFont", "sceFontPixelToPointH", &sceFontPixelToPointH, true);
    reg.register_by_name("sceFont", "sceFontPixelToPointV", &sceFontPixelToPointV, true);
    reg.register_by_name("sceFont", "sceFontPointToPixelH", &sceFontPointToPixelH, true);
    reg.register_by_name("sceFont", "sceFontPointToPixelV", &sceFontPointToPixelV, true);

    // The same functions in the libraries of the menu.
    reg.register_handler("sceLibFont_ARIB", 0x67F17ED7u, "sceFontNewLib", &sceFontNewLib, true);
    reg.register_handler("sceLibFont_ARIB", 0x574B6FBCu, "sceFontDoneLib", &sceFontDoneLib, true);
    reg.register_handler("sceLibFont_ARIB", 0xA834319Du, "sceFontOpen", &sceFontOpen, true);
    reg.register_handler("sceLibFont_ARIB", 0x57FCB733u, "sceFontOpenUserFile", &sceFontOpenUserFile, true);
    reg.register_handler("sceLibFont_ARIB", 0xBB8E7FE6u, "sceFontOpenUserMemory", &sceFontOpenUserMemory, true);
    reg.register_handler("sceLibFont_ARIB", 0x3AEA8CB6u, "sceFontClose", &sceFontClose, true);
    reg.register_handler("sceLibFont_ARIB", 0x02D7F94Bu, "sceFontFlush", &sceFontFlush, true);
    reg.register_handler("sceLibFont_ARIB", 0x27F6E642u, "sceFontGetNumFontList", &sceFontGetNumFontList, true);
    reg.register_handler("sceLibFont_ARIB", 0xBC75D85Bu, "sceFontGetFontList", &sceFontGetFontList, true);
    reg.register_handler("sceLibFont_ARIB", 0x5333322Du, "sceFontGetFontInfoByIndexNumber", &sceFontGetFontInfoByIndexNumber, true);
    reg.register_handler("sceLibFont_ARIB", 0x681E61A7u, "sceFontFindFont", &sceFontFindFont, true);
    reg.register_handler("sceLibFont_ARIB", 0x099EF33Cu, "sceFontFindOptimumFont", &sceFontFindOptimumFont, true);
    reg.register_handler("sceLibFont_ARIB", 0x0DA7535Eu, "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_handler("sceLibFont_ARIB", 0xDCC80C2Fu, "sceFontGetCharInfo", &sceFontGetCharInfo, true);
    reg.register_handler("sceLibFont_ARIB", 0xAA3DE7B5u, "sceFontGetShadowInfo", &sceFontGetShadowInfo, true);
    reg.register_handler("sceLibFont_ARIB", 0x5C3E4A9Eu, "sceFontGetCharImageRect", &sceFontGetCharImageRect, true);
    reg.register_handler("sceLibFont_ARIB", 0x48B06520u, "sceFontGetShadowImageRect", &sceFontGetShadowImageRect, true);
    reg.register_handler("sceLibFont_ARIB", 0x980F4895u, "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage, true);
    reg.register_handler("sceLibFont_ARIB", 0xCA1E6945u, "sceFontGetCharGlyphImage_Clip", &sceFontGetCharGlyphImage_Clip, true);
    reg.register_handler("sceLibFont_ARIB", 0x568BE516u, "sceFontGetShadowGlyphImage", &sceFontGetShadowGlyphImage, true);
    reg.register_handler("sceLibFont_ARIB", 0x5DCF6858u, "sceFontGetShadowGlyphImage_Clip", &sceFontGetShadowGlyphImage_Clip, true);
    reg.register_handler("sceLibFont_ARIB", 0xEE232411u, "sceFontSetAltCharacterCode", &sceFontSetAltCharacterCode, true);
    reg.register_handler("sceLibFont_ARIB", 0x48293280u, "sceFontSetResolution", &sceFontSetResolution, true);
    reg.register_handler("sceLibFont_ARIB", 0x74B21701u, "sceFontPixelToPointH", &sceFontPixelToPointH, true);
    reg.register_handler("sceLibFont_ARIB", 0xF8F0752Eu, "sceFontPixelToPointV", &sceFontPixelToPointV, true);
    reg.register_handler("sceLibFont_ARIB", 0x472694CDu, "sceFontPointToPixelH", &sceFontPointToPixelH, true);
    reg.register_handler("sceLibFont_ARIB", 0x3C4B7E82u, "sceFontPointToPixelV", &sceFontPointToPixelV, true);

    reg.register_handler("sceLibFont_HV", 0x67F17ED7u, "sceFontNewLib", &sceFontNewLib, true);
    reg.register_handler("sceLibFont_HV", 0x574B6FBCu, "sceFontDoneLib", &sceFontDoneLib, true);
    reg.register_handler("sceLibFont_HV", 0xA834319Du, "sceFontOpen", &sceFontOpen, true);
    reg.register_handler("sceLibFont_HV", 0x57FCB733u, "sceFontOpenUserFile", &sceFontOpenUserFile, true);
    reg.register_handler("sceLibFont_HV", 0xBB8E7FE6u, "sceFontOpenUserMemory", &sceFontOpenUserMemory, true);
    reg.register_handler("sceLibFont_HV", 0x3AEA8CB6u, "sceFontClose", &sceFontClose, true);
    reg.register_handler("sceLibFont_HV", 0x02D7F94Bu, "sceFontFlush", &sceFontFlush, true);
    reg.register_handler("sceLibFont_HV", 0x27F6E642u, "sceFontGetNumFontList", &sceFontGetNumFontList, true);
    reg.register_handler("sceLibFont_HV", 0xBC75D85Bu, "sceFontGetFontList", &sceFontGetFontList, true);
    reg.register_handler("sceLibFont_HV", 0x5333322Du, "sceFontGetFontInfoByIndexNumber", &sceFontGetFontInfoByIndexNumber, true);
    reg.register_handler("sceLibFont_HV", 0x681E61A7u, "sceFontFindFont", &sceFontFindFont, true);
    reg.register_handler("sceLibFont_HV", 0x099EF33Cu, "sceFontFindOptimumFont", &sceFontFindOptimumFont, true);
    reg.register_handler("sceLibFont_HV", 0x0DA7535Eu, "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_handler("sceLibFont_HV", 0xDCC80C2Fu, "sceFontGetCharInfo", &sceFontGetCharInfo, true);
    reg.register_handler("sceLibFont_HV", 0xAA3DE7B5u, "sceFontGetShadowInfo", &sceFontGetShadowInfo, true);
    reg.register_handler("sceLibFont_HV", 0x5C3E4A9Eu, "sceFontGetCharImageRect", &sceFontGetCharImageRect, true);
    reg.register_handler("sceLibFont_HV", 0x48B06520u, "sceFontGetShadowImageRect", &sceFontGetShadowImageRect, true);
    reg.register_handler("sceLibFont_HV", 0x980F4895u, "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage, true);
    reg.register_handler("sceLibFont_HV", 0xCA1E6945u, "sceFontGetCharGlyphImage_Clip", &sceFontGetCharGlyphImage_Clip, true);
    reg.register_handler("sceLibFont_HV", 0x568BE516u, "sceFontGetShadowGlyphImage", &sceFontGetShadowGlyphImage, true);
    reg.register_handler("sceLibFont_HV", 0x5DCF6858u, "sceFontGetShadowGlyphImage_Clip", &sceFontGetShadowGlyphImage_Clip, true);
    reg.register_handler("sceLibFont_HV", 0xEE232411u, "sceFontSetAltCharacterCode", &sceFontSetAltCharacterCode, true);
    reg.register_handler("sceLibFont_HV", 0x48293280u, "sceFontSetResolution", &sceFontSetResolution, true);
    reg.register_handler("sceLibFont_HV", 0x74B21701u, "sceFontPixelToPointH", &sceFontPixelToPointH, true);
    reg.register_handler("sceLibFont_HV", 0xF8F0752Eu, "sceFontPixelToPointV", &sceFontPixelToPointV, true);
    reg.register_handler("sceLibFont_HV", 0x472694CDu, "sceFontPointToPixelH", &sceFontPointToPixelH, true);
    reg.register_handler("sceLibFont_HV", 0x3C4B7E82u, "sceFontPointToPixelV", &sceFontPointToPixelV, true);
}

} // namespace anypsp::prx
