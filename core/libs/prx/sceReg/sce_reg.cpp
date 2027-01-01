#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceReg/registry_contents.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>

namespace anypsp::prx {
namespace {

// The public registry API uses fixed 27-byte names and little-endian key values.
// This virtual registry commits writes immediately, without touching host settings.
constexpr uint32_t invalid = 0x80000103u;
constexpr uint32_t exhausted = 0x80020190u;
// Recorded in pspautotests misc/reg, the last two by the authors of PPSSPP.
constexpr uint32_t no_registry = 0x80082715u;
constexpr uint32_t bad_path = 0x80082716u;
constexpr uint32_t missing = 0x80082718u;
constexpr uint32_t key_exists = 0x80082728u;
constexpr uint32_t bad_name = 0x80082738u;
constexpr uint32_t only_handle = 0; // there is one registry, and this is its handle
constexpr uint32_t no_handle = 0xFFFFFFFFu;
constexpr size_t name_size = 27;
constexpr size_t max_bytes = 4 * 1024 * 1024;
constexpr std::array<const char*, 4> roots = {"REGISTRY", "CONFIG", "DATA", "SYSPROFILE"};

GuestRegistry& registry_of(GuestMemory& mem) {
    auto& state = mem.registry();
    if (state.tree.empty()) {
        state.tree = registry_contents();
        for (auto& [path, keys] : state.tree) {
            for (auto& [name, key] : keys) key.id = state.next_key++;
        }
    }
    return state;
}

GuestRegistry::Keys* keys(GuestRegistry& state, uint32_t id) {
    const auto category = state.categories.find(id);
    if (category == state.categories.end()) return nullptr;
    const auto it = state.tree.find(category->second);
    return it == state.tree.end() ? nullptr : &it->second;
}

size_t used_bytes(const GuestRegistry& state) {
    size_t bytes = 0;
    for (const auto& [path, keys] : state.tree) {
        for (const auto& [name, key] : keys) bytes += key.bytes.size();
    }
    return bytes;
}

/// Removes a folder with all that is in it.
void remove_folder(GuestRegistry& state, const std::string& path) {
    const auto inside = [&](const std::string& other) { return other == path || other.starts_with(path + "/"); };
    std::erase_if(state.tree, [&](const auto& entry) { return inside(entry.first); });
    std::erase_if(state.categories, [&](const auto& entry) { return inside(entry.second); });
}

enum class Operation {
    OpenRegistry,
    CloseRegistry,
    FlushRegistry,
    RemoveRegistry,
    OpenCategory,
    CloseCategory,
    FlushCategory,
    RemoveCategory,
    CreateKey,
    RemoveKey,
    SetKeyValue,
    GetKeyValue,
    GetKeyValueByName,
    GetKeyInfo,
    GetKeyInfoByName,
    GetKeys,
    GetKeysNum,
    Exit
};

uint32_t operate(CpuContext& ctx, Operation op) {
    using enum Operation;
    if (!ctx.mem)
        return invalid;
    auto& mem = *ctx.mem;
    auto& state = registry_of(mem);
    auto a = ctx.r[4], b = ctx.r[5], c = ctx.r[6], d = ctx.r[7];
    if (op == Exit) {
        state.open_count = 0;
        state.categories.clear();
        return 0;
    }
    if (op == OpenRegistry) { // whatever its name
        mem.write_u32(c, only_handle);
        ++state.open_count;
        return 0;
    }
    if (op == RemoveRegistry) return 0; // nobody knows what a PSP does then, so nothing is lost
    if (op == OpenCategory || op == RemoveCategory || op == CloseRegistry || op == FlushRegistry) {
        if (op == OpenCategory) mem.write_u32(d, no_handle);
        if (a != only_handle) return no_registry;
        if (op == FlushRegistry) return 0;
        if (op == CloseRegistry) {
            if (state.open_count > 0u) --state.open_count;
            if (state.open_count == 0u) state.categories.clear();
            return 0;
        }
        if (b == 0u) return bad_name;
        auto path = mem.read_cstr(b, 256);
        if (path.empty() || path == "/" || path.size() >= 256) return bad_path;
        if (path[0] != '/') path.insert(0, "/");
        if (!state.tree.contains(path)) return missing;
        if (op == RemoveCategory) {
            remove_folder(state, path);
            const size_t end = path.rfind('/');
            if (const auto above = state.tree.find(path.substr(0, end)); above != state.tree.end()) {
                std::erase_if(above->second, [&](const auto& entry) { return entry.first == path.substr(end + 1); });
            }
            return 0;
        }
        if (state.categories.size() >= 1024) return exhausted;
        mem.write_u32(d, state.next_category);
        state.categories.emplace(state.next_category++, path);
        return 0;
    }
    auto* items = keys(state, a);
    if (!items)
        return invalid;
    if (op == CloseCategory) {
        state.categories.erase(a);
        return 0;
    }
    if (op == FlushCategory)
        return 0;
    if (op == GetKeysNum) {
        mem.write_u32(b, static_cast<uint32_t>(items->size()));
        return 0;
    }
    if (op == GetKeys) {
        const size_t count = std::min<size_t>(c, items->size());
        if (!count)
            return 0;
        auto* dest = mem.host_ptr(b, count * name_size);
        size_t pos = 0;
        for (const auto& [name, key] : *items) {
            if (pos == count)
                break;
            std::memset(dest, 0, name_size);
            std::memcpy(dest, name.data(), name.size());
            dest += name_size;
            ++pos;
        }
        return 0;
    }
    auto it = items->end();
    if (op == GetKeyValue) {
        it = std::find_if(items->begin(), items->end(),
                          [b](const auto& item) { return item.second.id == b; });
    } else {
        const auto name = mem.read_cstr(b, name_size);
        if (name.empty() || name.size() >= name_size)
            return invalid;
        it = GuestRegistry::find(*items, name);
        if (op == CreateKey) {
            if (it != items->end()) return key_exists;
            if (c < GuestRegistry::kFolder || c > GuestRegistry::kData || d > 65536) return invalid;
            if (items->size() >= 256 || used_bytes(state) + d > max_bytes || state.tree.size() >= 1024) return exhausted;
            const size_t size = c == GuestRegistry::kFolder ? 0 : c == GuestRegistry::kNumber ? 4 : d;
            items->emplace_back(name, GuestRegistry::Key{state.next_key++, c, std::vector<uint8_t>(size)});
            if (c == GuestRegistry::kFolder) state.tree.try_emplace(state.categories.at(a) + "/" + name);
            return 0;
        }
    }
    if (it == items->end())
        return missing;
    auto& key = it->second;
    if (op == RemoveKey) {
        if (key.type == GuestRegistry::kFolder) remove_folder(state, state.categories.at(a) + "/" + it->first);
        items->erase(it);
    } else if (op == SetKeyValue) {
        // Programs also hand over more than the four bytes of a number.
        const bool number = key.type == GuestRegistry::kNumber;
        if (key.type == GuestRegistry::kFolder || (number && d < 4) || d > 65536) return invalid;
        const size_t size = number ? 4 : d;
        if (used_bytes(state) + size > max_bytes) return exhausted;
        std::vector<uint8_t> bytes(size);
        if (size != 0) mem.read_block(c, bytes.data(), size);
        key.bytes = std::move(bytes);
    } else if (op == GetKeyInfo || op == GetKeyInfoByName) {
        const auto type = op == GetKeyInfo ? d : c;
        const auto size = op == GetKeyInfo ? ctx.r[8] : d;
        // Validate all outputs before writing any part of a multi-field response.
        if (op == GetKeyInfo && c)
            (void)mem.host_ptr(c, 4);
        if (type)
            (void)mem.host_ptr(type, 4);
        if (size)
            (void)mem.host_ptr(size, 4);
        if (op == GetKeyInfo && c)
            mem.write_u32(c, key.id);
        if (type)
            mem.write_u32(type, key.type);
        if (size)
            mem.write_u32(size, static_cast<uint32_t>(key.bytes.size()));
    } else {
        if (key.type == GuestRegistry::kNumber && d < 4) return invalid;
        if (const size_t size = std::min<size_t>(d, key.bytes.size())) mem.write_block(c, key.bytes.data(), size);
    }
    return 0;
}

template <Operation op> void registry_call(CpuContext* ctx) {
    try {
        ctx->r[2] = operate(*ctx, op);
    } catch (const MemoryAccessError&) {
        ctx->r[2] = invalid;
    }
}

void sceRegGetCategoryNumAtRoot(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] == only_handle ? 0u : no_registry;
    if (ctx->mem && ctx->r[2] == 0u && ctx->r[5] != 0u) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(roots.size()));
}
void sceRegGetCategoryListAtRoot(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] == only_handle ? 0u : no_registry;
    for (uint32_t i = 0; ctx->mem && ctx->r[2] == 0u && ctx->r[5] != 0u && i < std::min<size_t>(ctx->r[6], roots.size()); ++i) {
        std::array<char, name_size> name{};
        std::strcpy(name.data(), roots[i]);
        ctx->mem->write_block(ctx->r[5] + i * static_cast<uint32_t>(name_size), name.data(), name.size());
    }
}
void sceRegOpenRegistry(CpuContext* ctx) {
    registry_call<Operation::OpenRegistry>(ctx);
}
void sceRegCloseRegistry(CpuContext* ctx) {
    registry_call<Operation::CloseRegistry>(ctx);
}
void sceRegOpenCategory(CpuContext* ctx) {
    registry_call<Operation::OpenCategory>(ctx);
}
void sceRegCloseCategory(CpuContext* ctx) {
    registry_call<Operation::CloseCategory>(ctx);
}
void sceRegFlushCategory(CpuContext* ctx) {
    registry_call<Operation::FlushCategory>(ctx);
}
void sceRegFlushRegistry(CpuContext* ctx) {
    registry_call<Operation::FlushRegistry>(ctx);
}
void sceRegCreateKey(CpuContext* ctx) {
    registry_call<Operation::CreateKey>(ctx);
}
void sceRegSetKeyValue(CpuContext* ctx) {
    registry_call<Operation::SetKeyValue>(ctx);
}
void sceRegGetKeyInfo(CpuContext* ctx) {
    registry_call<Operation::GetKeyInfo>(ctx);
}
void sceRegGetKeysNum(CpuContext* ctx) {
    registry_call<Operation::GetKeysNum>(ctx);
}
void sceRegGetKeys(CpuContext* ctx) {
    registry_call<Operation::GetKeys>(ctx);
}
void sceRegGetKeyValue(CpuContext* ctx) {
    registry_call<Operation::GetKeyValue>(ctx);
}
void sceRegExit(CpuContext* ctx) {
    registry_call<Operation::Exit>(ctx);
}
void sceRegGetKeyInfoByName(CpuContext* ctx) {
    registry_call<Operation::GetKeyInfoByName>(ctx);
}
void sceRegGetKeyValueByName(CpuContext* ctx) {
    registry_call<Operation::GetKeyValueByName>(ctx);
}
void sceRegRemoveCategory(CpuContext* ctx) {
    registry_call<Operation::RemoveCategory>(ctx);
}
void sceRegRemoveKey(CpuContext* ctx) {
    registry_call<Operation::RemoveKey>(ctx);
}
void sceRegRemoveRegistry(CpuContext* ctx) {
    registry_call<Operation::RemoveRegistry>(ctx);
}

} // namespace

void register_sce_reg(nid::NidRegistry& reg) {
    reg.register_by_name("sceReg", "sceRegOpenRegistry", &sceRegOpenRegistry, true);
    reg.register_by_name("sceReg", "sceRegCloseRegistry", &sceRegCloseRegistry, true);
    reg.register_by_name("sceReg", "sceRegOpenCategory", &sceRegOpenCategory, true);
    reg.register_by_name("sceReg", "sceRegCloseCategory", &sceRegCloseCategory, true);
    reg.register_by_name("sceReg", "sceRegFlushCategory", &sceRegFlushCategory, true);
    reg.register_by_name("sceReg", "sceRegFlushRegistry", &sceRegFlushRegistry, true);
    reg.register_by_name("sceReg", "sceRegCreateKey", &sceRegCreateKey, true);
    reg.register_by_name("sceReg", "sceRegSetKeyValue", &sceRegSetKeyValue, true);
    reg.register_by_name("sceReg", "sceRegGetKeyInfo", &sceRegGetKeyInfo, true);
    reg.register_by_name("sceReg", "sceRegGetKeysNum", &sceRegGetKeysNum, true);
    reg.register_by_name("sceReg", "sceRegGetKeys", &sceRegGetKeys, true);
    reg.register_by_name("sceReg", "sceRegGetKeyValue", &sceRegGetKeyValue, true);
    reg.register_by_name("sceReg", "sceRegExit", &sceRegExit, true);
    reg.register_by_name("sceReg", "sceRegGetCategoryListAtRoot", &sceRegGetCategoryListAtRoot, true);
    reg.register_by_name("sceReg", "sceRegGetCategoryNumAtRoot", &sceRegGetCategoryNumAtRoot, true);
    reg.register_by_name("sceReg", "sceRegGetKeyInfoByName", &sceRegGetKeyInfoByName, true);
    reg.register_by_name("sceReg", "sceRegGetKeyValueByName", &sceRegGetKeyValueByName, true);
    reg.register_by_name("sceReg", "sceRegRemoveCategory", &sceRegRemoveCategory, true);
    reg.register_by_name("sceReg", "sceRegRemoveKey", &sceRegRemoveKey, true);
    reg.register_by_name("sceReg", "sceRegRemoveRegistry", &sceRegRemoveRegistry, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceReg_driver", "sceRegCloseCategory", &sceRegCloseCategory,
                          {0x1349B1B1u, 0x21928F15u, 0x4DA9D59Bu, 0x715ACB63u, 0xA1671F90u,
                           0xC2E5E478u, 0xD3CD942Du, 0xDD4D3684u, 0xFC742751u});
    reg.register_variants("sceReg_driver", "sceRegCloseRegistry", &sceRegCloseRegistry,
                          {0x046EEC93u, 0x0AFC554Du, 0x24DDA193u, 0x47047278u, 0x49D77D65u,
                           0x8B5C6948u, 0xA349B88Eu, 0xEFE7BE31u, 0xF3300EBFu});
    reg.register_variants("sceReg_driver", "sceRegCreateKey", &sceRegCreateKey,
                          {0x156AD3A9u, 0x1CE375BFu, 0x3B6CA1E6u, 0x65DBF7F8u, 0x74DF6953u,
                           0x762C35DCu, 0x79C81DCAu, 0x88F1377Bu, 0xF7487DB0u});
    reg.register_variants("sceReg_driver", "sceRegExit", &sceRegExit,
                          {0x5B06A7B9u, 0x746E6D70u, 0x9E1B914Eu, 0xB0264C6Du, 0xBDE681CFu,
                           0xC0725EF5u, 0xCBB5A10Cu, 0xCBBB6574u, 0xFE56B10Fu});
    reg.register_variants("sceReg_driver", "sceRegFlushCategory", &sceRegFlushCategory,
                          {0x0404652Cu, 0x14487594u, 0x1E75765Au, 0x55C9A620u, 0x992C1C29u,
                           0x9943E18Au, 0xD743A608u, 0xFC518070u, 0xFED2B205u});
    reg.register_variants("sceReg_driver", "sceRegFlushRegistry", &sceRegFlushRegistry,
                          {0x06A77C62u, 0x31F9DB91u, 0x3273A94Bu, 0x5FD4764Au, 0x64E3D443u,
                           0x90CEE4CDu, 0xAEF5B913u, 0xBC2ECC38u, 0xCA3CEDE6u});
    reg.register_variants("sceReg_driver", "sceRegGetKeyInfo", &sceRegGetKeyInfo,
                          {0x1D4E8BC4u, 0x400BB753u, 0x4A3CDD46u, 0x636D5C60u, 0x821E99ECu,
                           0x9980519Fu, 0xA81437D0u, 0xBA35DEEBu, 0xD58C391Fu});
    reg.register_variants("sceReg_driver", "sceRegGetKeyInfoByName", &sceRegGetKeyInfoByName,
                          {0x029B2F8Fu, 0x16093A5Bu, 0x55177D26u, 0x7149BA4Au, 0x8125A993u,
                           0xB223FA37u, 0xB4E27416u, 0xF2619407u, 0xFE6770A5u});
    reg.register_variants("sceReg_driver", "sceRegGetKeyValue", &sceRegGetKeyValue,
                          {0x08BEB24Cu, 0x20E93F2Du, 0x619AAFC8u, 0x693B0D7Fu, 0xA7C7B18Eu,
                           0xCDC72B4Du, 0xD0A0DEDBu, 0xD905CBF9u, 0xF4A3E396u});
    reg.register_variants("sceReg_driver", "sceRegGetKeyValueByName", &sceRegGetKeyValueByName,
                          {0x16600E6Eu, 0x19934DE0u, 0x23B685FAu, 0x36C36CDEu, 0x38415B9Fu,
                           0x4D81184Du, 0x5ECF94E4u, 0x73313DA4u, 0x94C624A9u});
    reg.register_variants("sceReg_driver", "sceRegGetKeys", &sceRegGetKeys,
                          {0x1E0BBDC6u, 0x204BAC6Bu, 0x4E285673u, 0x73B8B70Eu, 0xBAE3371Au,
                           0xC2C4FD72u, 0xC9D39BCAu, 0xD641AC6Eu, 0xE9844B3Du});
    reg.register_variants("sceReg_driver", "sceRegGetKeysNum", &sceRegGetKeysNum,
                          {0x180F213Fu, 0x38BC9D01u, 0x3B0592E2u, 0x9EC1712Eu, 0xA9799771u,
                           0xD323FC94u, 0xDA07D015u, 0xE9145A93u, 0xF8E1F5A1u});
    reg.register_variants("sceReg_driver", "sceRegOpenCategory", &sceRegOpenCategory,
                          {0x178B7336u, 0x4F471457u, 0x53CB4B85u, 0x6A37E343u, 0x89C0B286u,
                           0x8A0F5133u, 0x9C756292u, 0xBA1A6A86u, 0xF311FAB5u});
    reg.register_variants("sceReg_driver", "sceRegOpenRegistry", &sceRegOpenRegistry,
                          {0x0627AD6Bu, 0x179EB8C4u, 0x3D295B97u, 0x7CA7768Au, 0x7F17123Eu,
                           0x873EB4E1u, 0xDBA46704u, 0xE4D4F126u, 0xF77FE5D5u});
    reg.register_variants("sceReg_driver", "sceRegRemoveCategory", &sceRegRemoveCategory,
                          {0x1E4659C9u, 0x2BA9A12Du, 0x3579EF34u, 0x38E2F6CFu, 0x3F8C163Cu,
                           0x61DB9D06u, 0x81345068u, 0xAF9FBE8Eu, 0xE8C78216u});
    reg.register_variants("sceReg_driver", "sceRegRemoveKey", &sceRegRemoveKey,
                          {0x405D36C3u, 0x53D10D16u, 0x89DBFC66u, 0x8B0F30E7u, 0xB479B08Du,
                           0xCDE632DAu, 0xCE1606B8u, 0xECE409B6u, 0xFAF159F3u});
    reg.register_variants("sceReg_driver", "sceRegRemoveRegistry", &sceRegRemoveRegistry,
                          {0x0287BA34u, 0x03B9E96Fu, 0x079810CFu, 0x632E987Du, 0x88F8A3CFu,
                           0x949A46F3u, 0xC3DEEBC6u, 0xC4C9FD07u, 0xED8AA731u});
    reg.register_variants("sceReg_driver", "sceRegSetKeyValue", &sceRegSetKeyValue,
                          {0x43CF36BCu, 0x49C70163u, 0x5476A667u, 0x5A8BA982u, 0x98472F48u,
                           0xB0225124u, 0xB8FD8784u, 0xDC7EF81Cu, 0xFDD753D1u});
}

} // namespace anypsp::prx
