#include "gpu/shape_drawer.hpp"

#ifdef _WIN32

#include "gpu/d3d11_shader.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstring>
#include <map>
#include <span>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#undef DrawState // a macro of Windows

#ifdef _MSC_VER
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#endif

namespace anypsp::gpu {
namespace {

using Microsoft::WRL::ComPtr;

/// The commands that the shader looks at. Their names there are rXX.
constexpr std::array<uint8_t, 32> kRegisters = {
    0x1C, 0x1F, 0x20, 0x22, 0x24, 0x27, 0x28, 0xC0, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xCF, 0xD0, 0xD3,
    0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
};

// The same as in the shader.
struct CardShape {
    uint32_t kind = 0, state = 0;
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t flags = 0;
    int32_t level = 0;
    float inv_area = 0;
    std::array<float, 6> gradient{};
    std::array<std::array<float, 14>, 3> v{};
};
struct CardState {
    uint32_t color_base = 0, color_stride = 0, format = 0;
    uint32_t depth_on = 0, depth_base = 0, depth_stride = 0, depth_width = 0;
    uint32_t through = 0, blend = 0, z_test = 0, textured = 0, mip_count = 0, write_protect = 0;
    float depth_min = 0, depth_max = 0;
    std::array<uint32_t, 8> mip_at{}, mip_width{}, mip_height{};
    std::array<float, 8> mip_columns{}, mip_rows{};
    std::array<uint32_t, kRegisters.size()> r{};
};
struct Batch {
    uint32_t first_shape = 0;
    float view_width = 0, view_height = 0;
    uint32_t unused = 0;
};

constexpr uint32_t kBlock = 4096, kBlocks = ShapeDrawer::kVramSize / kBlock;
constexpr uint32_t kTexels = 32u << 20;
constexpr uint32_t kViewSize = 1024; // no target is larger

std::array<float, 14> values_of(const ScreenVertex& v) {
    return {v.color[0], v.color[1], v.color[2], v.color[3], v.u, v.v, v.q, v.z,
            v.specular[0], v.specular[1], v.specular[2], v.fog, v.x, v.y};
}

/// A buffer that gets new content for every batch and grows as needed.
class ListBuffer {
public:
    template <typename T> bool fill(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<T>& items) {
        if (items.size() > m_room) {
            const auto room = static_cast<uint32_t>(std::max<size_t>(items.size() * 2u, 1024u));
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = room * static_cast<uint32_t>(sizeof(T));
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = sizeof(T);
            m_room = 0;
            if (FAILED(device->CreateBuffer(&desc, nullptr, m_buffer.ReleaseAndGetAddressOf()))) return false;
            if (FAILED(device->CreateShaderResourceView(m_buffer.Get(), nullptr, m_view.ReleaseAndGetAddressOf()))) return false;
            m_room = room;
        }
        D3D11_MAPPED_SUBRESOURCE to{};
        if (FAILED(context->Map(m_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &to))) return false;
        std::memcpy(to.pData, items.data(), items.size() * sizeof(T));
        context->Unmap(m_buffer.Get(), 0);
        return true;
    }
    ID3D11ShaderResourceView* view() const { return m_view.Get(); }

private:
    ComPtr<ID3D11Buffer> m_buffer;
    ComPtr<ID3D11ShaderResourceView> m_view;
    size_t m_room = 0;
};

class D3d11Drawer final : public ShapeDrawer {
public:
    bool start(std::string& problem);
    bool draw(const Shape* shapes, size_t count, uint32_t depth_width, const uint8_t* vram) override;
    void read_back(uint32_t start, uint32_t end, uint8_t* vram) override;
    bool has_news() const override { return m_news.any(); }
    void memory_changed() override { m_memory_changed = true; }

private:
    void upload_changes(const uint8_t* vram);
    bool place_texture(const std::shared_ptr<const MipLevel>& mip, uint32_t& at);
    bool add_state(const DrawState& s, uint32_t depth_width);
    void add_shape(const Shape& shape);
    bool draw_lists();

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID3D11VertexShader> m_vertex_shader;
    ComPtr<ID3D11PixelShader> m_pixel_shader;
    ComPtr<ID3D11RasterizerState> m_no_culling;
    ComPtr<ID3D11Buffer> m_vram, m_vram_out, m_texels, m_batch;
    ComPtr<ID3D11UnorderedAccessView> m_vram_view;
    ComPtr<ID3D11ShaderResourceView> m_texels_view;
    ListBuffer m_shape_buffer, m_state_buffer;
    std::vector<CardShape> m_shapes;
    std::vector<CardState> m_states;

    // Places of decoded textures. Holding them keeps their addresses from being used again.
    std::map<const MipLevel*, std::pair<std::shared_ptr<const MipLevel>, uint32_t>> m_places;
    uint32_t m_texels_used = 0;

    std::vector<uint8_t> m_known = std::vector<uint8_t>(kVramSize); // what card and memory agreed on last
    std::bitset<kBlocks> m_news; // drawn on the card since then
    bool m_memory_changed = true;
};

bool D3d11Drawer::start(std::string& problem) {
    constexpr D3D_FEATURE_LEVEL kLevels[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1};
    const auto fails = [&](HRESULT result, const char* what) {
        if (SUCCEEDED(result)) return false;
        problem = what;
        return true;
    };
    if (fails(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, kLevels, 3, D3D11_SDK_VERSION, &m_device,
                                nullptr, &m_context), "no Direct3D 11.3")) {
        return false;
    }
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options{};
    m_device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options, sizeof(options));
    D3D11_FEATURE_DATA_FORMAT_SUPPORT2 words{DXGI_FORMAT_R16_UINT, 0};
    m_device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &words, sizeof(words));
    constexpr uint32_t kReadAndWrite = D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE;
    if (!options.ROVsSupported || (words.OutFormatSupport2 & kReadAndWrite) != kReadAndWrite) {
        problem = "the graphics card has no rasterizer ordered views";
        return false;
    }

    std::vector<std::pair<std::string, std::string>> names{{"REGISTERS", std::to_string(kRegisters.size())}};
    for (size_t i = 0; i < kRegisters.size(); ++i) {
        constexpr char kDigits[] = "0123456789ABCDEF";
        names.emplace_back(std::string{'r', kDigits[kRegisters[i] >> 4], kDigits[kRegisters[i] & 15]},
                           "r[" + std::to_string(i) + "]");
    }
    std::vector<D3D_SHADER_MACRO> macros;
    for (const auto& [name, value] : names) macros.push_back({name.c_str(), value.c_str()});
    macros.push_back({nullptr, nullptr});
    const auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& code) {
        ComPtr<ID3DBlob> messages;
        if (SUCCEEDED(D3DCompile(kShapeShader, sizeof(kShapeShader) - 1u, "shapes", macros.data(), nullptr, entry, target,
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages))) {
            return true;
        }
        problem = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "the shader does not compile";
        return false;
    };
    ComPtr<ID3DBlob> vertex_code, pixel_code;
    if (!compile("vs_main", "vs_5_0", vertex_code) || !compile("ps_main", "ps_5_0", pixel_code)) return false;
    if (fails(m_device->CreateVertexShader(vertex_code->GetBufferPointer(), vertex_code->GetBufferSize(), nullptr,
                                           &m_vertex_shader), "vertex shader") ||
        fails(m_device->CreatePixelShader(pixel_code->GetBufferPointer(), pixel_code->GetBufferSize(), nullptr,
                                          &m_pixel_shader), "pixel shader")) {
        return false;
    }

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = kVramSize;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    D3D11_BUFFER_DESC out = desc;
    out.BindFlags = 0;
    out.Usage = D3D11_USAGE_STAGING;
    out.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    D3D11_BUFFER_DESC texels{};
    texels.ByteWidth = kTexels * 4u;
    texels.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_BUFFER_DESC batch{};
    batch.ByteWidth = sizeof(Batch);
    batch.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_UNORDERED_ACCESS_VIEW_DESC words_view{};
    words_view.Format = DXGI_FORMAT_R16_UINT;
    words_view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    words_view.Buffer.NumElements = kVramSize / 2u;
    D3D11_SHADER_RESOURCE_VIEW_DESC texels_view{};
    texels_view.Format = DXGI_FORMAT_R32_UINT;
    texels_view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    texels_view.Buffer.NumElements = kTexels;
    const D3D11_SUBRESOURCE_DATA zeros{m_known.data(), 0, 0};
    return !fails(m_device->CreateRasterizerState(&raster, &m_no_culling), "rasterizer state") &&
           !fails(m_device->CreateBuffer(&desc, &zeros, &m_vram), "video memory") &&
           !fails(m_device->CreateBuffer(&out, nullptr, &m_vram_out), "memory to read back") &&
           !fails(m_device->CreateBuffer(&texels, nullptr, &m_texels), "texture memory") &&
           !fails(m_device->CreateBuffer(&batch, nullptr, &m_batch), "constants") &&
           !fails(m_device->CreateUnorderedAccessView(m_vram.Get(), &words_view, &m_vram_view), "video memory view") &&
           !fails(m_device->CreateShaderResourceView(m_texels.Get(), &texels_view, &m_texels_view), "texture view");
}

/// Copies what programs wrote. Blocks with news differ from the card, but not from m_known.
void D3d11Drawer::upload_changes(const uint8_t* vram) {
    if (!std::exchange(m_memory_changed, false)) return;
    for (uint32_t block = 0; block < kBlocks;) {
        const auto differs = [&](uint32_t b) {
            return b < kBlocks && std::memcmp(vram + size_t{b} * kBlock, m_known.data() + size_t{b} * kBlock, kBlock) != 0;
        };
        uint32_t end = block;
        while (differs(end)) ++end;
        if (end == block) {
            ++block;
            continue;
        }
        const D3D11_BOX box{block * kBlock, 0, 0, end * kBlock, 1, 1};
        std::memcpy(m_known.data() + box.left, vram + box.left, box.right - box.left);
        m_context->UpdateSubresource(m_vram.Get(), 0, &box, vram + box.left, 0, 0);
        block = end;
    }
}

void D3d11Drawer::read_back(uint32_t start, uint32_t end, uint8_t* vram) {
    const uint32_t last = std::min(kBlocks, (end + kBlock - 1u) / kBlock);
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    for (uint32_t block = start / kBlock; block < last; ++block) {
        if (!m_news[block]) continue;
        if (!runs.empty() && runs.back().second == block * kBlock) runs.back().second += kBlock;
        else runs.emplace_back(block * kBlock, (block + 1u) * kBlock);
        m_news[block] = false;
    }
    if (runs.empty()) return;
    for (const auto& [from, to] : runs) {
        const D3D11_BOX box{from, 0, 0, to, 1, 1};
        m_context->CopySubresourceRegion(m_vram_out.Get(), 0, from, 0, 0, m_vram.Get(), 0, &box);
    }
    D3D11_MAPPED_SUBRESOURCE data{};
    if (FAILED(m_context->Map(m_vram_out.Get(), 0, D3D11_MAP_READ, 0, &data))) return;
    for (const auto& [from, to] : runs) {
        std::memcpy(vram + from, static_cast<const uint8_t*>(data.pData) + from, to - from);
        std::memcpy(m_known.data() + from, vram + from, to - from);
    }
    m_context->Unmap(m_vram_out.Get(), 0);
}

/// False when there is no room left.
bool D3d11Drawer::place_texture(const std::shared_ptr<const MipLevel>& mip, uint32_t& at) {
    if (const auto known = m_places.find(mip.get()); known != m_places.end()) {
        at = known->second.second;
        return true;
    }
    const auto size = static_cast<uint32_t>(mip->rgba.size());
    if (size > kTexels - m_texels_used) return false;
    at = m_texels_used;
    const D3D11_BOX box{at * 4u, 0, 0, (at + size) * 4u, 1, 1};
    m_context->UpdateSubresource(m_texels.Get(), 0, &box, mip->rgba.data(), 0, 0);
    m_texels_used += size;
    m_places[mip.get()] = {mip, at};
    return true;
}

bool D3d11Drawer::add_state(const DrawState& s, uint32_t depth_width) {
    CardState c;
    c.color_base = s.regs[0x9C] & 0x1FFFF0u;
    c.color_stride = s.target.color_stride;
    c.format = s.target.format;
    c.depth_on = s.target.depth ? 1u : 0u;
    c.depth_base = s.regs[0x9E] & 0x1FFFF0u;
    c.depth_stride = s.target.depth_stride;
    c.depth_width = depth_width;
    c.through = s.through;
    c.blend = s.blend;
    c.z_test = s.z_test;
    c.textured = s.textured && !s.clearing;
    c.mip_count = s.mip_count;
    c.write_protect = s.write_protect;
    c.depth_min = s.depth_min;
    c.depth_max = s.depth_max;
    c.mip_columns = s.mip_columns;
    c.mip_rows = s.mip_rows;
    for (size_t i = 0; i < kRegisters.size(); ++i) c.r[i] = s.regs[kRegisters[i]];
    for (uint32_t level = 0; c.textured && level < s.mips.size() && level < std::max(1u, s.mip_count); ++level) {
        const auto& mip = s.mips[level];
        if (!mip) break;
        if (!place_texture(mip, c.mip_at[level])) return false;
        c.mip_width[level] = mip->width;
        c.mip_height[level] = mip->height;
    }
    m_states.push_back(c);
    return true;
}

void D3d11Drawer::add_shape(const Shape& shape) {
    const DrawState& s = *shape.state;
    CardShape c;
    c.kind = static_cast<uint32_t>(shape.kind);
    c.state = static_cast<uint32_t>(m_states.size() - 1u);
    c.x0 = shape.x0;
    c.y0 = shape.y0;
    c.x1 = shape.x1;
    c.y1 = shape.y1;
    c.flags = (shape.finish_color ? 1u : 0u) | (shape.sampling.per_pixel ? 2u : 0u);
    c.level = shape.sampling.level;
    c.gradient = shape.sampling.gradient;
    for (size_t i = 0; i < 3u; ++i) c.v[i] = values_of(shape.v[i]);
    const ScreenVertex &a = shape.v[0], &b = shape.v[1];
    switch (shape.kind) {
    case Shape::Kind::Triangle:
        c.inv_area = 1.0f / ((shape.v[2].x - a.x) * (b.y - a.y) - (shape.v[2].y - a.y) * (b.x - a.x));
        break;
    case Shape::Kind::Sprite:
        if (s.through || (s.regs[0xC0] & 3u) != 1u) {
            for (size_t i = 0; i < 2u; ++i) {
                c.v[i][4] = shape.v[i].u / shape.v[i].q;
                c.v[i][5] = shape.v[i].v / shape.v[i].q;
                c.v[i][6] = 1.0f;
            }
        }
        break;
    case Shape::Kind::Line: {
        // One point for each step, as PixelWriter::draw_line() does.
        c.kind = static_cast<uint32_t>(Shape::Kind::Point);
        const std::array<float, 14> va = c.v[0], vb = c.v[1];
        const float length = std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y));
        const int32_t steps = std::max(1, static_cast<int32_t>(std::ceil(length)));
        for (int32_t i = 0; i <= steps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(steps), n = 1.0f - t;
            c.x0 = c.x1 = static_cast<int32_t>(std::floor(a.x * n + b.x * t));
            c.y0 = c.y1 = static_cast<int32_t>(std::floor(a.y * n + b.y * t));
            if (c.x0 < shape.x0 || c.x0 > shape.x1 || c.y0 < shape.y0 || c.y0 > shape.y1) continue;
            for (size_t k = 0; k < va.size(); ++k) c.v[0][k] = va[k] * n + vb[k] * t;
            m_shapes.push_back(c);
        }
        return;
    }
    default: break;
    }
    m_shapes.push_back(c);
}

bool D3d11Drawer::draw_lists() {
    if (m_shapes.empty()) return true;
    if (!m_shape_buffer.fill(m_device.Get(), m_context.Get(), m_shapes) ||
        !m_state_buffer.fill(m_device.Get(), m_context.Get(), m_states)) {
        return false;
    }
    const Batch batch{0, static_cast<float>(kViewSize), static_cast<float>(kViewSize), 0};
    m_context->UpdateSubresource(m_batch.Get(), 0, nullptr, &batch, 0, 0);
    const D3D11_VIEWPORT view{0, 0, static_cast<float>(kViewSize), static_cast<float>(kViewSize), 0, 1};
    ID3D11ShaderResourceView* const lists[] = {m_shape_buffer.view(), m_state_buffer.view(), m_texels_view.Get()};
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_vertex_shader.Get(), nullptr, 0);
    m_context->VSSetConstantBuffers(0, 1, m_batch.GetAddressOf());
    m_context->VSSetShaderResources(0, 1, lists);
    m_context->PSSetShader(m_pixel_shader.Get(), nullptr, 0);
    m_context->PSSetShaderResources(0, 3, lists);
    m_context->RSSetState(m_no_culling.Get());
    m_context->RSSetViewports(1, &view);
    m_context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 1, m_vram_view.GetAddressOf(), nullptr);
    m_context->DrawInstanced(6, static_cast<uint32_t>(m_shapes.size()), 0, 0);
    m_shapes.clear();
    m_states.clear();
    return true;
}

bool D3d11Drawer::draw(const Shape* shapes, size_t count, uint32_t depth_width, const uint8_t* vram) {
    upload_changes(vram);
    m_shapes.clear();
    m_states.clear();
    const DrawState* state = nullptr;
    for (const Shape& shape : std::span(shapes, count)) {
        if (shape.state != state) {
            state = shape.state;
            if (!add_state(*state, depth_width)) {
                // No room for its textures: finish what uses the others, then start again.
                draw_lists();
                m_states.clear();
                m_places.clear();
                m_texels_used = 0;
                add_state(*state, depth_width);
            }
        }
        add_shape(shape);
    }
    if (!draw_lists()) return false;
    const auto touch = [&](uint32_t start, uint32_t end) {
        for (uint32_t b = start / kBlock; b < std::min(kBlocks, (end + kBlock - 1u) / kBlock); ++b) m_news[b] = true;
    };
    int32_t top = shapes[0].y0, bottom = shapes[0].y1;
    for (const Shape& shape : std::span(shapes, count)) {
        top = std::min(top, shape.y0);
        bottom = std::max(bottom, shape.y1);
    }
    const auto rows = [&](uint32_t reg, uint32_t stride, uint32_t block) {
        const uint32_t base = state->regs[reg] & 0x1FFFF0u;
        const uint32_t start = base + static_cast<uint32_t>(top) * stride, end = base + static_cast<uint32_t>(bottom + 1) * stride;
        touch(start & ~(block - 1u), (end + block - 1u) & ~(block - 1u));
    };
    rows(0x9C, state->target.color_stride, 1);
    for (const Shape& shape : std::span(shapes, count)) {
        if (shape.state->target.depth) {
            state = shape.state;
            rows(0x9E, state->target.depth_stride, 0x10000);
            break;
        }
    }
    return true;
}

} // namespace

std::unique_ptr<ShapeDrawer> make_shape_drawer(std::string& problem) {
    auto drawer = std::make_unique<D3d11Drawer>();
    if (!drawer->start(problem)) return nullptr;
    return drawer;
}

} // namespace anypsp::gpu

#else

namespace anypsp::gpu {

std::unique_ptr<ShapeDrawer> make_shape_drawer(std::string& problem) {
    problem = "only written for Windows so far";
    return nullptr;
}

} // namespace anypsp::gpu

#endif
