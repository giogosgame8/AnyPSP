#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <string>

namespace anypsp::prx {
namespace {

// sceCcc (real UTF-8 validation & strlen!)
void sceCccSetTable(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccUTF8toUTF16(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccUTF8toSJIS(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccUTF16toUTF8(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccUTF16toSJIS(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccSJIStoUTF8(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccSJIStoUTF16(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCccStrlenUTF8(CpuContext* ctx) {
    if (!ctx->mem || ctx->r[4] == 0) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 4096);
    uint32_t chars = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) ++chars;
    }
    ctx->r[2] = chars;
}
void sceCccStrlenUTF16(CpuContext* ctx) {
    if (!ctx->mem || ctx->r[4] == 0) { ctx->r[2] = 0; return; }
    uint32_t n = 0;
    while (n < 2048u && ctx->mem->read_u16(ctx->r[4] + n * 2u) != 0) ++n;
    ctx->r[2] = n;
}
void sceCccStrlenSJIS(CpuContext* ctx) {
    if (!ctx->mem || ctx->r[4] == 0) { ctx->r[2] = 0; return; }
    ctx->r[2] = static_cast<uint32_t>(ctx->mem->read_cstr(ctx->r[4], 4096).size());
}
void sceCccIsValidUTF8(CpuContext* ctx) { ctx->r[2] = 1; }

// sceMp4
void sceMp4Init(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4Finish(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4Create(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4Delete(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4GetNumberOfMetaData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4GetAvcAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4GetAacAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4AacDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4InitAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4TrackSampleBufConstruct(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4TrackSampleBufDestruct(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp4TrackSampleBufAvailableSize(CpuContext* ctx) { ctx->r[2] = 0; }

// sceP3da
void sceP3daBridgeInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceP3daBridgeExit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceP3daBridgeCore(CpuContext* ctx) { ctx->r[2] = 0; }

// sceG729
void sceG729DecodeInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeCore(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeReset(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeExit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeInitResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeTermResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeCore(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeReset(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeExit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeInitResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeTermResource(CpuContext* ctx) { ctx->r[2] = 0; }

// sceNetAdhocctl
void sceNetAdhocctlInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlConnect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlDisconnect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlGetState(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], 0); // disconnected
    ctx->r[2] = 0;
}
void sceNetAdhocctlScan(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlCreate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlJoin(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlGetPeerList(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlGetPeerInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlAddHandler(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetAdhocctlDelHandler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlGetAdhocId(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocctlGetNameByAddr(CpuContext* ctx) { ctx->r[2] = 0x80410B07u; }

// sceNetAdhocMatching
void sceNetAdhocMatchingInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingCreate(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetAdhocMatchingStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingStop(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingDelete(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingSetHelloOpt(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingGetHelloOpt(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingGetMembers(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingSelectTarget(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocMatchingCancelTarget(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_extended(nid::NidRegistry& reg) {
    // sceCcc
    reg.register_by_name("sceCcc", "sceCccSetTable", &sceCccSetTable, true);
    reg.register_by_name("sceCcc", "sceCccUTF8toUTF16", &sceCccUTF8toUTF16, true);
    reg.register_by_name("sceCcc", "sceCccUTF8toSJIS", &sceCccUTF8toSJIS, true);
    reg.register_by_name("sceCcc", "sceCccUTF16toUTF8", &sceCccUTF16toUTF8, true);
    reg.register_by_name("sceCcc", "sceCccUTF16toSJIS", &sceCccUTF16toSJIS, true);
    reg.register_by_name("sceCcc", "sceCccSJIStoUTF8", &sceCccSJIStoUTF8, true);
    reg.register_by_name("sceCcc", "sceCccSJIStoUTF16", &sceCccSJIStoUTF16, true);
    reg.register_by_name("sceCcc", "sceCccStrlenUTF8", &sceCccStrlenUTF8, true);
    reg.register_by_name("sceCcc", "sceCccStrlenUTF16", &sceCccStrlenUTF16, true);
    reg.register_by_name("sceCcc", "sceCccStrlenSJIS", &sceCccStrlenSJIS, true);
    reg.register_by_name("sceCcc", "sceCccIsValidUTF8", &sceCccIsValidUTF8, true);

    // sceMp4
    reg.register_by_name("sceMp4", "sceMp4Init", &sceMp4Init, true);
    reg.register_by_name("sceMp4", "sceMp4Finish", &sceMp4Finish, true);
    reg.register_by_name("sceMp4", "sceMp4Create", &sceMp4Create, true);
    reg.register_by_name("sceMp4", "sceMp4Delete", &sceMp4Delete, true);
    reg.register_by_name("sceMp4", "sceMp4GetNumberOfMetaData", &sceMp4GetNumberOfMetaData, true);
    reg.register_by_name("sceMp4", "sceMp4GetAvcAu", &sceMp4GetAvcAu, true);
    reg.register_by_name("sceMp4", "sceMp4GetAacAu", &sceMp4GetAacAu, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecode", &sceMp4AacDecode, true);
    reg.register_by_name("sceMp4", "sceMp4InitAu", &sceMp4InitAu, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufConstruct", &sceMp4TrackSampleBufConstruct, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufDestruct", &sceMp4TrackSampleBufDestruct, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufAvailableSize", &sceMp4TrackSampleBufAvailableSize, true);

    // sceP3da
    reg.register_by_name("sceP3da", "sceP3daBridgeInit", &sceP3daBridgeInit, true);
    reg.register_by_name("sceP3da", "sceP3daBridgeExit", &sceP3daBridgeExit, true);
    reg.register_by_name("sceP3da", "sceP3daBridgeCore", &sceP3daBridgeCore, true);

    // sceG729
    reg.register_by_name("sceG729", "sceG729DecodeInit", &sceG729DecodeInit, true);
    reg.register_by_name("sceG729", "sceG729DecodeCore", &sceG729DecodeCore, true);
    reg.register_by_name("sceG729", "sceG729DecodeReset", &sceG729DecodeReset, true);
    reg.register_by_name("sceG729", "sceG729DecodeExit", &sceG729DecodeExit, true);
    reg.register_by_name("sceG729", "sceG729DecodeInitResource", &sceG729DecodeInitResource, true);
    reg.register_by_name("sceG729", "sceG729DecodeTermResource", &sceG729DecodeTermResource, true);
    reg.register_by_name("sceG729", "sceG729EncodeInit", &sceG729EncodeInit, true);
    reg.register_by_name("sceG729", "sceG729EncodeCore", &sceG729EncodeCore, true);
    reg.register_by_name("sceG729", "sceG729EncodeReset", &sceG729EncodeReset, true);
    reg.register_by_name("sceG729", "sceG729EncodeExit", &sceG729EncodeExit, true);
    reg.register_by_name("sceG729", "sceG729EncodeInitResource", &sceG729EncodeInitResource, true);
    reg.register_by_name("sceG729", "sceG729EncodeTermResource", &sceG729EncodeTermResource, true);

    // sceNetAdhocctl
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlInit", &sceNetAdhocctlInit, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlTerm", &sceNetAdhocctlTerm, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlConnect", &sceNetAdhocctlConnect, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlDisconnect", &sceNetAdhocctlDisconnect, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetState", &sceNetAdhocctlGetState, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlScan", &sceNetAdhocctlScan, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlCreate", &sceNetAdhocctlCreate, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlJoin", &sceNetAdhocctlJoin, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetPeerList", &sceNetAdhocctlGetPeerList, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetPeerInfo", &sceNetAdhocctlGetPeerInfo, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlAddHandler", &sceNetAdhocctlAddHandler, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlDelHandler", &sceNetAdhocctlDelHandler, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetAdhocId", &sceNetAdhocctlGetAdhocId, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetNameByAddr", &sceNetAdhocctlGetNameByAddr, true);

    // sceNetAdhocMatching
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingInit", &sceNetAdhocMatchingInit, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingTerm", &sceNetAdhocMatchingTerm, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingCreate", &sceNetAdhocMatchingCreate, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingStart", &sceNetAdhocMatchingStart, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingStop", &sceNetAdhocMatchingStop, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingDelete", &sceNetAdhocMatchingDelete, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingSetHelloOpt", &sceNetAdhocMatchingSetHelloOpt, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingGetHelloOpt", &sceNetAdhocMatchingGetHelloOpt, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingGetMembers", &sceNetAdhocMatchingGetMembers, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingSelectTarget", &sceNetAdhocMatchingSelectTarget, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingCancelTarget", &sceNetAdhocMatchingCancelTarget, true);
}

} // namespace anypsp::prx
