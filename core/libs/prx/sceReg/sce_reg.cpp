#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <string>
#include <unordered_map>

namespace anypsp::prx {
namespace {

uint32_t g_next_reg_handle = 1;
uint32_t g_next_cat_handle = 100;
std::unordered_map<uint32_t, std::string> g_categories;

void sceRegOpenRegistry(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) {
        ctx->mem->write_u32(ctx->r[6], g_next_reg_handle++);
    }
    ctx->r[2] = 0;
}

void sceRegCloseRegistry(CpuContext* ctx) { ctx->r[2] = 0; }

void sceRegOpenCategory(CpuContext* ctx) {
    std::string cat = "/CONFIG/SYSTEM";
    if (ctx->mem && ctx->r[5] != 0) {
        cat = ctx->mem->read_cstr(ctx->r[5]);
    }
    const uint32_t h = g_next_cat_handle++;
    g_categories[h] = std::move(cat);
    if (ctx->mem && ctx->r[7] != 0) {
        ctx->mem->write_u32(ctx->r[7], h);
    }
    ctx->r[2] = 0;
}

void sceRegCloseCategory(CpuContext* ctx) {
    g_categories.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceRegGetKeyValue(CpuContext* ctx) {
    // r4=hCat, r5=keyHandle (or name), r6=buf, r7=size
    if (ctx->mem && ctx->r[6] != 0 && ctx->r[7] >= 4) {
        // Default integer registry value (1 = English / Cross confirm)
        ctx->mem->write_u32(ctx->r[6], 1u);
    }
    ctx->r[2] = 0;
}

void sceRegFlushCategory(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegFlushRegistry(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegCreateKey(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegSetKeyValue(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegGetKeyInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegGetKeysNum(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceRegGetKeys(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegExit(CpuContext* ctx) { g_categories.clear(); ctx->r[2] = 0; }
void sceRegGetCategoryNumAtRoot(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceRegGetCategoryListAtRoot(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegGetKeyInfoByName(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegGetKeyValueByName(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0 && ctx->r[7] >= 4) ctx->mem->write_u32(ctx->r[6], 1u);
    ctx->r[2] = 0;
}
void sceRegRemoveCategory(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegRemoveKey(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRegRemoveRegistry(CpuContext* ctx) { ctx->r[2] = 0; }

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
}

} // namespace anypsp::prx
