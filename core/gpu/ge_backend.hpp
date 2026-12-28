#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace anypsp::gpu {

enum class GeCmd : uint8_t {
    Nop = 0x00,
    Vaddr = 0x01,
    Iaddr = 0x02,
    Prim = 0x04,
    Bezier = 0x05,
    Spline = 0x06,
    BoundingBox = 0x07,
    Jump = 0x08,
    BoundingJump = 0x09,
    Call = 0x0A,
    Ret = 0x0B,
    End = 0x0C,
    Signal = 0x0E,
    Finish = 0x0F,
    Base = 0x10,
    VertexType = 0x12,
    OffsetAddr = 0x13,
    Origin = 0x14,
    Region1 = 0x15,
    Region2 = 0x16,
    TextureMapEnable = 0x1E,
    AlphaBlendEnable = 0x21,
    ZTestEnable = 0x23,
    BoneMatrixNum = 0x2A,
    BoneMatrixData = 0x2B,
    WorldMatrixNum = 0x3A,
    WorldMatrixData = 0x3B,
    ViewMatrixNum = 0x3C,
    ViewMatrixData = 0x3D,
    ProjMatrixNum = 0x3E,
    ProjMatrixData = 0x3F,
    TexGenMatrixNum = 0x40,
    TexGenMatrixData = 0x41,
    ViewportXScale = 0x42,
    ViewportYScale = 0x43,
    ViewportZScale = 0x44,
    ViewportXPos = 0x45,
    ViewportYPos = 0x46,
    ViewportZPos = 0x47,
    OffsetX = 0x4C,
    OffsetY = 0x4D,
    FrameBufPtr = 0x9C,
    ZBufPtr = 0x9E,
    TexAddr0 = 0xA0,
    TexBufWidth0 = 0xA8,
    ClutAddr = 0xB0,
    ClutAddrUpper = 0xB1,
    TexSize0 = 0xB8,
    TexMapMode = 0xC0,
    TexMode = 0xC2,
    TexFormat = 0xC3,
    LoadClut = 0xC4,
    ClutFormat = 0xC5,
    TexFilter = 0xC6,
    TexWrap = 0xC7,
    TexFunc = 0xC9,
    TexFlush = 0xCB,
    ClearMode = 0xD3,
    Scissor1 = 0xD4,
    Scissor2 = 0xD5,
    DepthFunc = 0xDE,
    BlendMode = 0xDF,
    TransferStart = 0xEA,
};

struct GeCommand {
    uint8_t opcode = 0;
    uint32_t data = 0; // 24-bit payload
    uint32_t addr = 0; // guest address where fetched
};

class GeBackend {
public:
    virtual ~GeBackend() = default;
    virtual void on_command(const GeCommand& cmd) = 0;
    virtual void on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                         uint32_t iaddr) = 0;
    /// Bezier or spline surface; `data` is the command's payload with the number of control points.
    virtual void on_curve(bool /*spline*/, uint32_t /*data*/, uint32_t /*vaddr*/, uint32_t /*iaddr*/) {}
    /// Returns false when all the vertices are outside of the picture on the same side.
    virtual bool on_bounding_box(uint32_t /*vertex_count*/, uint32_t /*vaddr*/, uint32_t /*iaddr*/) { return true; }
    virtual void on_finish() = 0;
    /// Makes everything drawn so far visible in memory.
    virtual void flush() {}
};

class NullGeBackend final : public GeBackend {
public:
    void on_command(const GeCommand&) override {}
    void on_prim(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void on_finish() override {}
};

class RecordingGeBackend final : public GeBackend {
public:
    void on_command(const GeCommand& cmd) override { commands.push_back(cmd); }
    void on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                 uint32_t iaddr) override {
        prims.push_back({prim_type, vertex_count, vaddr, iaddr});
    }
    void on_finish() override { ++finish_count; }

    struct RecordedPrim {
        uint32_t prim_type = 0;
        uint32_t vertex_count = 0;
        uint32_t vaddr = 0;
        uint32_t iaddr = 0;
    };

    std::vector<GeCommand> commands;
    std::vector<RecordedPrim> prims;
    uint32_t finish_count = 0;
};

} // namespace anypsp::gpu
