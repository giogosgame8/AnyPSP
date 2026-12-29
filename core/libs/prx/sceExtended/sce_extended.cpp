#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <string>

namespace anypsp::prx {
namespace {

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

} // namespace

void register_sce_extended(nid::NidRegistry& reg) {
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
}

} // namespace anypsp::prx
