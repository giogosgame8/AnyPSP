#include "gpu/shape_drawer.hpp"
#include "gpu/worker_pool.hpp"

#ifdef _WIN32

#include "gpu/d3d11_shader.hpp"
#include "gpu/ge_math.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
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
    std::array<float, 4> gradient{};
    std::array<std::array<float, 14>, 3> v{};
    // A triangle only needs the places and texture coordinates of its corners. Instead of their other values this has
    // the planes: the base in the first corner, the slopes in the others.
    std::array<Plane, 3> texture{}; // of triangles and sprites, see TexturePlanes
    std::array<float, 3> unit{};
    int32_t rows_down = 0, columns_back = 0; // see Shape
};
struct CardState {
    uint32_t color_base = 0, color_stride = 0, format = 0;
    uint32_t depth_on = 0, depth_base = 0, depth_stride = 0, depth_width = 0;
    uint32_t through = 0, blend = 0, z_test = 0, textured = 0, mip_count = 0, write_protect = 0;
    float depth_min = 0, depth_max = 0;
    std::array<uint32_t, 8> mip_at{}, mip_width{}, mip_height{}, mip_times{};
    std::array<float, 8> mip_columns{}, mip_rows{};
    std::array<uint32_t, kRegisters.size()> r{};
};
struct Batch {
    uint32_t first_shape = 0;
    float view_width = 0, view_height = 0;
    uint32_t scale = 1;
    uint32_t most_looks = 1;
    std::array<uint32_t, 3> unused{};
};
struct Piece {
    static constexpr uint32_t kSize = 64;
    uint32_t start = 0; // in words
    std::array<uint8_t, kSize> bytes{};
};
struct CardPicture {
    uint32_t start = 0, stride = 0, format = 0, width = 0, height = 0, scale = 0; // in words
    uint32_t from_pixels = 0, crispness = 0; // copy_texture(): the target and how many times as large
    float left = 0, top = 0, across = 1, down = 1;
};

struct Shading {
    float focal_x = 0, focal_y = 0, center_x = 0, center_y = 0;
    float depth_far = 0, depth_part = 0, strength = 0, glow = 0;
    uint32_t left = 0, top = 0, width = 0, height = 0; // in places
    std::array<float, 3> sun{};
    float shadows = 0;
    uint32_t glow_width = 0, glow_height = 0; // in cells
    uint32_t across = 0, down = 0;            // the way of cs_blur()
};

constexpr uint32_t kBlock = 4096, kBlocks = ShapeDrawer::kVramSize / kBlock;
constexpr uint32_t kTexels = 32u << 20;
constexpr uint32_t kCopyTexels = 4u << 20; // the most for one texture of something that was drawn
constexpr uint32_t kViewSize = 1024; // no target is larger
constexpr uint32_t kGlowCell = 2; // pixels of the PSP in each direction, as in the shader
constexpr uint32_t kGlowCells = (kViewSize / kGlowCell) * (kViewSize / kGlowCell);
constexpr uint32_t kMostEnlarged = 8192;
constexpr uint32_t kSceneSize = 512u * 4u * 272u; // bytes of a whole picture, at most

std::array<float, 14> values_of(const ScreenVertex& v) {
    return {v.color[0], v.color[1], v.color[2], v.color[3], v.u, v.v, v.q, v.z,
            v.specular[0], v.specular[1], v.specular[2], v.fog, v.x, v.y};
}

/// A buffer that gets new content for every batch and grows as needed.
class ListBuffer {
public:
    template <typename T> bool fill(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<T>& items) {
        m_used = m_room; // replaces everything
        uint32_t first = 0;
        return append(device, context, items, first);
    }

    /// Writes behind what is there already, which the card may still be reading, and sets `first` to the place. A buffer that is
    /// full starts again with new memory. Doing that for every batch made the driver wait: it only has so much of it.
    template <typename T>
    bool append(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<T>& items, uint32_t& first, size_t least_room = 1024) {
        if (items.size() > m_room) {
            const auto room = static_cast<uint32_t>(std::max(items.size() * 2u, least_room));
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
            m_room = m_used = room;
        }
        const bool fits = items.size() <= m_room - m_used;
        D3D11_MAPPED_SUBRESOURCE to{};
        if (FAILED(context->Map(m_buffer.Get(), 0, fits ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &to))) return false;
        if (!fits) m_used = 0;
        std::memcpy(static_cast<uint8_t*>(to.pData) + m_used * sizeof(T), items.data(), items.size() * sizeof(T));
        context->Unmap(m_buffer.Get(), 0);
        first = static_cast<uint32_t>(m_used);
        m_used += items.size();
        return true;
    }
    ID3D11ShaderResourceView* view() const { return m_view.Get(); }

private:
    ComPtr<ID3D11Buffer> m_buffer;
    ComPtr<ID3D11ShaderResourceView> m_view;
    size_t m_room = 0, m_used = 0; // in items
};

class D3d11Drawer final : public ShapeDrawer {
public:
    bool start(std::string& problem, const std::filesystem::path& shaders);
    bool draw(const Shape* shapes, size_t count, uint32_t depth_width, const uint8_t* vram) override;
    void read_back(uint32_t start, uint32_t end, uint8_t* vram) override;
    std::shared_ptr<const MipLevel> copy_texture(const Picture& picture, const uint8_t* vram) override;
    void read_textures() override;
    TextureCheck check_textures() override;
    bool has_news(uint32_t start, uint32_t end) const override { return m_news.any() && was_drawn(start, end); }
    void memory_changed(uint32_t start, uint32_t end) override;
    uint32_t set_quality(uint32_t scale, bool smooth, uint8_t* vram) override;
    void set_look(const Look& look) override { m_look = look; }
    bool show_picture(const WindowPlace& place, const Picture& picture, const uint32_t* pixels, const uint8_t* vram) override;
    bool read_picture(const Picture& picture, const uint8_t* vram, std::vector<uint32_t>& out, uint32_t* width) override;

private:
    void upload_changes(const uint8_t* vram);
    void upload_blocks(const uint8_t* vram, const std::bitset<kBlocks>& wanted);
    bool place_texture(const std::shared_ptr<const MipLevel>& mip, uint32_t& at);
    bool add_state(const DrawState& s, uint32_t depth_width);
    /// The 3D scene that is being drawn, for Look::shaded_corners, Look::shadows and Look::glow.
    struct Scene {
        bool is_open = false;
        CardState state;
        Eye eye;
        int32_t x0 = 0, y0 = 0, x1 = -1, y1 = -1;
        std::array<float, 3> sun{};
        bool sun_is_set = false;
    };
    Scene m_scene;
    bool m_was_shaded = false; // since the depth was cleared
    void add_to_scene(const Shape& shape);
    bool ends_scene(const DrawState& next) const;
    void finish_scene();
    bool looks_change_scenes() const { return m_look.shaded_corners != 0u || m_look.shadows != 0u || m_look.glow != 0u; }
    std::array<ComPtr<ID3D11ComputeShader>, 2> m_shade_shader, m_apply_shader, m_bright_shader, m_glow_shader;
    ComPtr<ID3D11ComputeShader> m_blur_shader;
    ComPtr<ID3D11UnorderedAccessView> m_glow_view;
    ComPtr<ID3D11Buffer> m_shading;
    ComPtr<ID3D11UnorderedAccessView> m_shades_view;
    size_t m_shades_room = 0;
    CardShape card_shape(const Shape& shape, uint32_t state) const;
    void make_shapes();
    bool draw_lists();
    bool make_vram(uint32_t scale, bool smooth);
    bool open_window(const WindowPlace& place);
    void use_picture(const CardPicture& info);
    static bool is_inside(const Picture& picture);
    CardPicture info_of(const Picture& picture) const;

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID3D11VertexShader> m_vertex_shader;
    // The second one of each pair is for smooth colors.
    std::array<ComPtr<ID3D11PixelShader>, 2> m_pixel_shader, m_show_shader;
    std::array<ComPtr<ID3D11ComputeShader>, 2> m_picture_shader;
    ComPtr<ID3D11VertexShader> m_whole_window;
    ComPtr<ID3D11ComputeShader> m_upload_shader, m_edges_shader, m_enlarge_shader, m_crisp_shader;
    Look m_look;
    ComPtr<IDXGISwapChain1> m_screen;
    void* m_window = nullptr;
    int32_t m_window_width = 0, m_window_height = 0;
    ComPtr<ID3D11RasterizerState> m_no_culling;
    ComPtr<ID3D11Buffer> m_vram, m_vram_out, m_texels, m_batch, m_picture_info, m_picture_out;
    std::array<ComPtr<ID3D11Buffer>, 2> m_picture; // a step reads one and writes the other
    ComPtr<ID3D11UnorderedAccessView> m_vram_view;
    std::array<ComPtr<ID3D11UnorderedAccessView>, 2> m_picture_view;
    std::array<ComPtr<ID3D11ShaderResourceView>, 2> m_picture_reader;
    bool make_picture(CardPicture& info, size_t& at);
    size_t m_picture_room = 0;
    uint32_t m_scale = 1, m_wanted_scale = 1;
    bool m_smooth = false;
    ComPtr<ID3D11Buffer> m_full_colors;
    ComPtr<ID3D11UnorderedAccessView> m_full_colors_view;
    ComPtr<ID3D11ShaderResourceView> m_vram_reader, m_full_colors_reader;
    ComPtr<ID3D11ShaderResourceView> m_texels_view;
    ListBuffer m_shape_buffer, m_state_buffer, m_scene_buffer, m_piece_buffer, m_pixel_buffer;
    std::vector<uint32_t> m_pixels;
    std::vector<Piece> m_pieces;
    std::vector<CardShape> m_shapes;
    std::vector<std::pair<const Shape*, uint32_t>> m_queue; // what they are made of, and their states
    WorkerPool m_pool{std::clamp(std::thread::hardware_concurrency() / 2u, 1u, 8u)};
    std::vector<LinePixel> m_line;
    std::vector<CardState> m_states;

    // Places of decoded textures. Holding them keeps their addresses from being used again.
    std::map<const MipLevel*, std::pair<std::shared_ptr<const MipLevel>, uint32_t>> m_places;
    uint32_t m_texels_used = 0;
    /// Textures that only the card has. m_places knows them too.
    std::vector<std::shared_ptr<MipLevel>> m_copies;
    /// The last one. Pictures are often painted in strips, with the same texture for each.
    Picture m_last_picture{};
    std::weak_ptr<const MipLevel> m_last_copy;
    uint64_t m_last_changes = 0, m_changes = 0; // of video memory
    ComPtr<ID3D11UnorderedAccessView> m_texels_writer;
    std::array<ComPtr<ID3D11ComputeShader>, 2> m_texture_shader;
    bool was_drawn(uint32_t start, uint32_t end) const;
    void forget_textures();

    std::vector<uint8_t> m_known = std::vector<uint8_t>(kVramSize); // what card and memory agreed on last
    std::bitset<kBlocks> m_news; // drawn on the card since then
    std::bitset<kBlocks> m_sharp; // in part drawn with more pixels than `vram` can have
    /// Where drawing went, in bytes. Games keep palettes and textures next to a picture, even between its rows.
    struct Drawn {
        uint32_t base = 0, stride = 0; // stride 0: one piece from `left` to `right`
        uint32_t left = 0, right = 0, top = 0, bottom = 0;
        bool touches(uint32_t start, uint32_t end) const;
    };
    std::vector<Drawn> m_drawn;
    void add_drawn(const Drawn& area);
    std::bitset<kBlocks> m_changed; // where others may have written since upload_changes()
    bool m_all_changed = true;
};

/// What the compiler made of the shaders, by a number for their text. In a file each one has that number, its length, a number for
/// its content, and the content.
class CompiledShaders {
public:
    void load(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        for (std::array<uint64_t, 3> head; in.read(reinterpret_cast<char*>(head.data()), sizeof(head)) && head[1] <= kLargest;) {
            ComPtr<ID3DBlob> code;
            if (FAILED(D3DCreateBlob(static_cast<SIZE_T>(head[1]), &code)) ||
                !in.read(static_cast<char*>(code->GetBufferPointer()), static_cast<std::streamsize>(head[1]))) {
                break;
            }
            if (number_for(content(code)) == head[2]) m_shaders.emplace(head[0], code);
        }
        m_has_news = false;
    }
    ComPtr<ID3DBlob> find(const std::string& text) {
        const auto found = m_shaders.find(key_of(text));
        if (found == m_shaders.end()) return nullptr;
        m_used.insert(found->first);
        return found->second;
    }
    void add(const std::string& text, const ComPtr<ID3DBlob>& code) {
        m_shaders[key_of(text)] = code;
        m_used.insert(key_of(text));
        m_has_news = true;
    }
    void save(const std::filesystem::path& file) const {
        if (!m_has_news || file.empty()) return;
        std::filesystem::path unfinished = file;
        unfinished += ".new";
        std::error_code error;
        {
            std::ofstream out(unfinished, std::ios::binary);
            for (const auto& [key, code] : m_shaders) {
                if (!m_used.contains(key)) continue; // of another version
                const std::array<uint64_t, 3> head{key, code->GetBufferSize(), number_for(content(code))};
                out.write(reinterpret_cast<const char*>(head.data()), sizeof(head));
                out.write(static_cast<const char*>(code->GetBufferPointer()), static_cast<std::streamsize>(code->GetBufferSize()));
            }
            if (!out) return;
        }
        std::filesystem::rename(unfinished, file, error);
    }

private:
    static constexpr uint64_t kLargest = 1u << 24;

    static std::string_view content(const ComPtr<ID3DBlob>& code) {
        return {static_cast<const char*>(code->GetBufferPointer()), code->GetBufferSize()};
    }
    /// FNV-1a
    static uint64_t number_for(std::string_view bytes) {
        uint64_t number = 0xCBF29CE484222325u;
        for (const char byte : bytes) number = (number ^ static_cast<uint8_t>(byte)) * 0x100000001B3u;
        return number;
    }
    static uint64_t key_of(const std::string& text) { return number_for(std::to_string(D3D_COMPILER_VERSION) + text); }

    std::map<uint64_t, ComPtr<ID3DBlob>> m_shaders;
    std::set<uint64_t> m_used;
    bool m_has_news = false;
};

bool D3d11Drawer::start(std::string& problem, const std::filesystem::path& shaders) {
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
    D3D11_FEATURE_DATA_D3D11_OPTIONS writing{};
    m_device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &writing, sizeof(writing));
    if (!writing.MapNoOverwriteOnDynamicBufferSRV) {
        problem = "the graphics card cannot take new shapes while it draws";
        return false;
    }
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
    std::string definitions;
    for (const auto& [name, value] : names) {
        macros.push_back({name.c_str(), value.c_str()});
        definitions += name + "=" + value + " ";
    }
    macros.push_back({nullptr, nullptr});
    macros.push_back({nullptr, nullptr});
    const std::string textures = std::string(kSmoothColors) + kTextureShader;
    std::string reciprocals = "static const uint reciprocals[128] = {";
    for (const auto& [start, slope] : kReciprocal) reciprocals += std::to_string(start * 256 - slope) + "u,";
    reciprocals += "};\n";
    const std::string shapes = reciprocals + kSmoothColors + kShapeShader + kShapePixels, pictures = std::string(kSmoothColors) + kPictureShader;
    const std::string scene = "#define RasterizerOrderedBuffer RWBuffer\n" + reciprocals + kSmoothColors + kShapeShader + kShapePixels +
                              kSceneConstants;
    const std::string shading = scene + kShadingShader, glowing = scene + kGlowShader;
    static CompiledShaders compiled; // tests start many drawers
    compiled.load(shaders);
    const auto compile = [&](std::string_view source, const char* entry, const char* target, ComPtr<ID3DBlob>& code) {
        const std::string name = definitions + entry + (macros[macros.size() - 2u].Name ? " smooth " : " ") + std::string(source);
        if ((code = compiled.find(name))) return true;
        ComPtr<ID3DBlob> messages;
        if (SUCCEEDED(D3DCompile(source.data(), source.size(), "drawer", macros.data(), nullptr, entry, target,
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages))) {
            compiled.add(name, code);
            return true;
        }
        problem = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "the shader does not compile";
        return false;
    };
    ComPtr<ID3DBlob> vertex_code, upload_code, window_code, edges_code, enlarge_code, crisp_code, blur_code;
    if (!compile(shapes, "vs_main", "vs_5_0", vertex_code) || !compile(kUploadShader, "cs_main", "cs_5_0", upload_code) ||
        !compile(pictures, "vs_main", "vs_5_0", window_code) || !compile(pictures, "cs_edges", "cs_5_0", edges_code) ||
        !compile(pictures, "cs_enlarge", "cs_5_0", enlarge_code) || !compile(pictures, "cs_crisp", "cs_5_0", crisp_code) ||
        !compile(glowing, "cs_blur", "cs_5_0", blur_code)) {
        return false;
    }
    if (fails(m_device->CreateVertexShader(vertex_code->GetBufferPointer(), vertex_code->GetBufferSize(), nullptr,
                                           &m_vertex_shader), "vertex shader") ||
        fails(m_device->CreateVertexShader(window_code->GetBufferPointer(), window_code->GetBufferSize(), nullptr,
                                           &m_whole_window), "vertex shader") ||
        fails(m_device->CreateComputeShader(upload_code->GetBufferPointer(), upload_code->GetBufferSize(), nullptr,
                                            &m_upload_shader), "upload shader") ||
        fails(m_device->CreateComputeShader(edges_code->GetBufferPointer(), edges_code->GetBufferSize(), nullptr,
                                            &m_edges_shader), "picture shader") ||
        fails(m_device->CreateComputeShader(enlarge_code->GetBufferPointer(), enlarge_code->GetBufferSize(), nullptr,
                                            &m_enlarge_shader), "picture shader") ||
        fails(m_device->CreateComputeShader(crisp_code->GetBufferPointer(), crisp_code->GetBufferSize(), nullptr,
                                            &m_crisp_shader), "picture shader") ||
        fails(m_device->CreateComputeShader(blur_code->GetBufferPointer(), blur_code->GetBufferSize(), nullptr,
                                            &m_blur_shader), "glow shader")) {
        return false;
    }
    for (size_t smooth = 0; smooth < 2u; ++smooth) {
        if (smooth) macros[macros.size() - 2u] = {"SMOOTH", "1"};
        ComPtr<ID3DBlob> draw, show, read, copy, shade, apply, bright, glow;
        if (!compile(shapes, "ps_main", "ps_5_0", draw) || !compile(pictures, "ps_main", "ps_5_0", show) ||
            !compile(pictures, "cs_main", "cs_5_0", read) || !compile(textures, "cs_main", "cs_5_0", copy) ||
            !compile(shading, "cs_shade", "cs_5_0", shade) || !compile(shading, "cs_apply", "cs_5_0", apply) ||
            !compile(glowing, "cs_bright", "cs_5_0", bright) || !compile(glowing, "cs_glow", "cs_5_0", glow)) {
            return false;
        }
        if (fails(m_device->CreatePixelShader(draw->GetBufferPointer(), draw->GetBufferSize(), nullptr, &m_pixel_shader[smooth]),
                  "pixel shader") ||
            fails(m_device->CreatePixelShader(show->GetBufferPointer(), show->GetBufferSize(), nullptr, &m_show_shader[smooth]),
                  "window shader") ||
            fails(m_device->CreateComputeShader(read->GetBufferPointer(), read->GetBufferSize(), nullptr,
                                                &m_picture_shader[smooth]), "picture shader") ||
            fails(m_device->CreateComputeShader(copy->GetBufferPointer(), copy->GetBufferSize(), nullptr,
                                                &m_texture_shader[smooth]), "texture shader") ||
            fails(m_device->CreateComputeShader(shade->GetBufferPointer(), shade->GetBufferSize(), nullptr,
                                                &m_shade_shader[smooth]), "shading shader") ||
            fails(m_device->CreateComputeShader(apply->GetBufferPointer(), apply->GetBufferSize(), nullptr,
                                                &m_apply_shader[smooth]), "shading shader") ||
            fails(m_device->CreateComputeShader(bright->GetBufferPointer(), bright->GetBufferSize(), nullptr,
                                                &m_bright_shader[smooth]), "glow shader") ||
            fails(m_device->CreateComputeShader(glow->GetBufferPointer(), glow->GetBufferSize(), nullptr,
                                                &m_glow_shader[smooth]), "glow shader")) {
            return false;
        }
    }
    compiled.save(shaders);

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    D3D11_BUFFER_DESC out{};
    out.ByteWidth = kVramSize;
    out.Usage = D3D11_USAGE_STAGING;
    out.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    D3D11_BUFFER_DESC texels{};
    texels.ByteWidth = kTexels * 4u;
    texels.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    D3D11_BUFFER_DESC batch{};
    batch.ByteWidth = sizeof(Batch);
    batch.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_BUFFER_DESC picture = batch;
    picture.ByteWidth = sizeof(CardPicture);
    D3D11_BUFFER_DESC shading_info = batch;
    shading_info.ByteWidth = sizeof(Shading);
    D3D11_BUFFER_DESC glow_cells{};
    glow_cells.ByteWidth = kGlowCells * 2u * 12u; // cs_blur() reads one half and writes the other
    glow_cells.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    glow_cells.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    glow_cells.StructureByteStride = 12;
    ComPtr<ID3D11Buffer> glow;
    D3D11_SHADER_RESOURCE_VIEW_DESC texels_view{};
    texels_view.Format = DXGI_FORMAT_R32_UINT;
    texels_view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    texels_view.Buffer.NumElements = kTexels;
    D3D11_UNORDERED_ACCESS_VIEW_DESC texels_writer{};
    texels_writer.Format = DXGI_FORMAT_R32_UINT;
    texels_writer.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    texels_writer.Buffer.NumElements = kTexels;
    return !fails(m_device->CreateRasterizerState(&raster, &m_no_culling), "rasterizer state") &&
           !fails(make_vram(1, false) ? S_OK : E_FAIL, "video memory") &&
           !fails(m_device->CreateBuffer(&picture, nullptr, &m_picture_info), "constants") &&
           !fails(m_device->CreateBuffer(&shading_info, nullptr, &m_shading), "constants") &&
           !fails(m_device->CreateBuffer(&glow_cells, nullptr, &glow), "memory for the glow") &&
           !fails(m_device->CreateUnorderedAccessView(glow.Get(), nullptr, &m_glow_view), "memory for the glow") &&
           !fails(m_device->CreateBuffer(&out, nullptr, &m_vram_out), "memory to read back") &&
           !fails(m_device->CreateBuffer(&texels, nullptr, &m_texels), "texture memory") &&
           !fails(m_device->CreateBuffer(&batch, nullptr, &m_batch), "constants") &&
           !fails(m_device->CreateShaderResourceView(m_texels.Get(), &texels_view, &m_texels_view), "texture view") &&
           !fails(m_device->CreateUnorderedAccessView(m_texels.Get(), &texels_writer, &m_texels_writer), "texture view");
}

/// Makes room for scale * scale copies of video memory. Their content is lost.
bool D3d11Drawer::make_vram(uint32_t scale, bool smooth) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = kVramSize * scale * scale;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    D3D11_UNORDERED_ACCESS_VIEW_DESC words{};
    words.Format = DXGI_FORMAT_R16_UINT;
    words.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    words.Buffer.NumElements = desc.ByteWidth / 2u;
    D3D11_SHADER_RESOURCE_VIEW_DESC reading{};
    reading.Format = words.Format;
    reading.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    reading.Buffer.NumElements = words.Buffer.NumElements;
    ComPtr<ID3D11Buffer> vram, colors;
    ComPtr<ID3D11UnorderedAccessView> view, colors_view;
    ComPtr<ID3D11ShaderResourceView> reader, colors_reader;
    if (FAILED(m_device->CreateBuffer(&desc, nullptr, &vram)) ||
        FAILED(m_device->CreateUnorderedAccessView(vram.Get(), &words, &view)) ||
        FAILED(m_device->CreateShaderResourceView(vram.Get(), &reading, &reader))) {
        return false;
    }
    if (smooth) {
        desc.ByteWidth *= 2u; // 32 bits for each word
        words.Format = reading.Format = DXGI_FORMAT_R32_UINT;
        if (FAILED(m_device->CreateBuffer(&desc, nullptr, &colors)) ||
            FAILED(m_device->CreateUnorderedAccessView(colors.Get(), &words, &colors_view)) ||
            FAILED(m_device->CreateShaderResourceView(colors.Get(), &reading, &colors_reader))) {
            return false;
        }
        constexpr UINT kNothing[4]{};
        m_context->ClearUnorderedAccessViewUint(colors_view.Get(), kNothing);
    }
    m_vram_reader = std::move(reader);
    m_full_colors = std::move(colors);
    m_full_colors_view = std::move(colors_view);
    m_full_colors_reader = std::move(colors_reader);
    m_smooth = smooth;
    m_vram = std::move(vram);
    m_vram_view = std::move(view);
    m_scale = scale;
    m_all_changed = true;
    m_changed.set();
    return true;
}

uint32_t D3d11Drawer::set_quality(uint32_t scale, bool smooth, uint8_t* vram) {
    scale = std::clamp(scale, 1u, kMostScale);
    if (scale == m_wanted_scale && smooth == m_smooth) return m_scale;
    m_scene.is_open = false; // its places are gone
    read_back(0, kVramSize, vram);
    m_wanted_scale = scale;
    while (!make_vram(scale, smooth)) {
        if (--scale == 0u) return 0;
    }
    return m_scale;
}

/// Copies what programs wrote.
void D3d11Drawer::upload_changes(const uint8_t* vram) {
    if (m_changed.any()) upload_blocks(vram, std::exchange(m_changed, {}));
}

void D3d11Drawer::memory_changed(uint32_t start, uint32_t end) {
    for (uint32_t block = start / kBlock; block * kBlock < std::min(end, kVramSize); ++block) m_changed[block] = true;
}

/// Blocks with news differ from the card, but not from m_known.
void D3d11Drawer::upload_blocks(const uint8_t* vram, const std::bitset<kBlocks>& wanted) {
    const bool all = std::exchange(m_all_changed, false);
    m_pieces.clear();
    for (uint32_t block = 0; block < kVramSize; block += kBlock) {
        if (!all && !wanted[block / kBlock]) continue;
        const size_t before = m_pieces.size();
        if (!all && std::memcmp(vram + block, m_known.data() + block, kBlock) == 0) continue;
        // Only what really changed, because the rest may have been drawn sharper than `vram` knows.
        for (uint32_t at = block; at < block + kBlock; at += Piece::kSize) {
            if (!all && std::memcmp(vram + at, m_known.data() + at, Piece::kSize) == 0) continue;
            Piece& piece = m_pieces.emplace_back();
            piece.start = at / 2u;
            std::memcpy(piece.bytes.data(), vram + at, Piece::kSize);
        }
        std::memcpy(m_known.data() + block, vram + block, kBlock);
        if (m_pieces.size() - before == kBlock / Piece::kSize) m_sharp[block / kBlock] = false;
    }
    if (!m_pieces.empty()) ++m_changes;
    if (m_pieces.empty() || !m_piece_buffer.fill(m_device.Get(), m_context.Get(), m_pieces)) return;
    ID3D11ShaderResourceView* const list = m_piece_buffer.view();
    m_context->CSSetShader(m_upload_shader.Get(), nullptr, 0);
    m_context->CSSetUnorderedAccessViews(0, 1, m_vram_view.GetAddressOf(), nullptr);
    m_context->CSSetShaderResources(0, 1, &list);
    m_context->Dispatch(static_cast<uint32_t>(m_pieces.size()), m_scale * m_scale, 1);
}

bool D3d11Drawer::is_inside(const Picture& picture) {
    const uint32_t bytes = picture.format == 3u ? 4u : 2u;
    return picture.width != 0u && picture.height != 0u && picture.width <= kViewSize && picture.height <= kViewSize &&
           picture.stride >= picture.width * bytes && picture.stride <= 4u * kViewSize && picture.start < kVramSize &&
           picture.stride * (picture.height - 1u) + picture.width * bytes <= kVramSize - picture.start;
}

CardPicture D3d11Drawer::info_of(const Picture& picture) const {
    CardPicture info;
    info.start = picture.start / 2u;
    info.stride = picture.stride / 2u;
    info.format = picture.format;
    info.width = picture.width;
    info.height = picture.height;
    info.scale = m_scale;
    return info;
}

/// The window's own pictures. False when it cannot have them.
bool D3d11Drawer::open_window(const WindowPlace& place) {
    if (m_screen && m_window == place.window) {
        if (m_window_width == place.window_width && m_window_height == place.window_height) return true;
        m_window_width = place.window_width;
        m_window_height = place.window_height;
        return SUCCEEDED(m_screen->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0));
    }
    m_screen.Reset();
    ComPtr<IDXGIDevice> device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(m_device.As(&device)) || FAILED(device->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const auto window = static_cast<HWND>(place.window);
    if (FAILED(factory->CreateSwapChainForHwnd(m_device.Get(), window, &desc, nullptr, nullptr, &m_screen))) return false;
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES); // the window does that itself
    m_window = place.window;
    m_window_width = place.window_width;
    m_window_height = place.window_height;
    return true;
}

bool D3d11Drawer::show_picture(const WindowPlace& place, const Picture& picture, const uint32_t* pixels, const uint8_t* vram) {
    if (place.width <= 0 || place.height <= 0 || (!pixels && !is_inside(picture)) || !open_window(place)) return false;
    if (!pixels && m_scene.is_open && m_scene.state.color_base == picture.start) finish_scene();
    CardPicture info = info_of(picture);
    if (pixels) {
        m_pixels.assign(pixels, pixels + size_t{picture.width} * picture.height);
        if (!m_pixel_buffer.fill(m_device.Get(), m_context.Get(), m_pixels)) return false;
        info.from_pixels = 1;
    } else {
        upload_changes(vram);
        m_changed.set(); // once for each picture, in case somebody kept a pointer and writes without telling
    }
    ID3D11ShaderResourceView* shown = m_pixel_buffer.view();
    if (m_look.smooth_edges || m_look.crispness != 0u || m_look.enlarged_width != 0u) {
        size_t made = 0;
        if (!make_picture(info, made)) return false;
        shown = m_picture_reader[made].Get();
    }
    info.left = static_cast<float>(place.x);
    info.top = static_cast<float>(place.y);
    info.across = static_cast<float>(place.width);
    info.down = static_cast<float>(place.height);
    m_context->UpdateSubresource(m_picture_info.Get(), 0, nullptr, &info, 0, 0);

    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> target;
    if (FAILED(m_screen->GetBuffer(0, IID_PPV_ARGS(&back))) || FAILED(m_device->CreateRenderTargetView(back.Get(), nullptr, &target))) {
        return false;
    }
    constexpr float kBlack[4] = {0, 0, 0, 1};
    m_context->ClearRenderTargetView(target.Get(), kBlack);
    // Reading needs the end of all writing.
    ID3D11UnorderedAccessView* const none[2]{};
    m_context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    m_context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    const D3D11_VIEWPORT view{info.left, info.top, info.across, info.down, 0, 1};
    ID3D11ShaderResourceView* const sources[3] = {m_vram_reader.Get(), m_full_colors_reader.Get(), shown};
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_whole_window.Get(), nullptr, 0);
    m_context->PSSetShader(m_show_shader[m_smooth].Get(), nullptr, 0);
    m_context->PSSetConstantBuffers(0, 1, m_picture_info.GetAddressOf());
    m_context->PSSetShaderResources(0, 3, sources);
    m_context->RSSetState(m_no_culling.Get());
    m_context->RSSetViewports(1, &view);
    m_context->Draw(3, 0);
    ID3D11ShaderResourceView* const nothing[3]{};
    m_context->PSSetShaderResources(0, 3, nothing);
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    return SUCCEEDED(m_screen->Present(0, 0));
}

/// Puts a picture together in m_picture[at] and gives it the look that the user wants. `info` then describes the result.
bool D3d11Drawer::make_picture(CardPicture& info, size_t& at) {
    if (info.from_pixels != 0u) info.scale = 1;
    uint32_t width = info.width * info.scale, height = info.height * info.scale;
    const uint32_t new_width = std::min(m_look.enlarged_width, kMostEnlarged), new_height = std::min(m_look.enlarged_height, kMostEnlarged);
    const bool enlarge = new_width >= width && new_height >= height && (new_width > width || new_height > height);
    const size_t size = enlarge ? size_t{new_width} * new_height : size_t{width} * height;
    if (size > m_picture_room) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<uint32_t>(size * 4u);
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = 4;
        D3D11_BUFFER_DESC copy{};
        copy.ByteWidth = desc.ByteWidth;
        copy.Usage = D3D11_USAGE_STAGING;
        copy.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        m_picture_room = 0;
        for (size_t i = 0; i < m_picture.size(); ++i) {
            if (FAILED(m_device->CreateBuffer(&desc, nullptr, m_picture[i].ReleaseAndGetAddressOf())) ||
                FAILED(m_device->CreateUnorderedAccessView(m_picture[i].Get(), nullptr, m_picture_view[i].ReleaseAndGetAddressOf())) ||
                FAILED(m_device->CreateShaderResourceView(m_picture[i].Get(), nullptr, m_picture_reader[i].ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        if (FAILED(m_device->CreateBuffer(&copy, nullptr, m_picture_out.ReleaseAndGetAddressOf()))) return false;
        m_picture_room = size;
    }
    const auto run = [&](ID3D11ComputeShader* step, ID3D11ShaderResourceView* pixels, size_t to) {
        m_context->UpdateSubresource(m_picture_info.Get(), 0, nullptr, &info, 0, 0);
        ID3D11ShaderResourceView* const sources[3] = {m_vram_reader.Get(), m_full_colors_reader.Get(), pixels};
        // What is read must not be bound for writing, and the other way around.
        ID3D11UnorderedAccessView* const targets[2] = {m_picture_view[to].Get(), nullptr};
        m_context->CSSetShader(step, nullptr, 0);
        m_context->CSSetUnorderedAccessViews(0, 2, targets, nullptr);
        m_context->CSSetShaderResources(0, 3, sources);
        m_context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
        ID3D11ShaderResourceView* const nothing[3]{};
        ID3D11UnorderedAccessView* const none[2]{};
        m_context->CSSetShaderResources(0, 3, nothing);
        m_context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    };
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    m_context->CSSetConstantBuffers(0, 1, m_picture_info.GetAddressOf());
    at = 0;
    run(m_picture_shader[m_smooth].Get(), m_pixel_buffer.view(), at);
    info.from_pixels = 1;
    info.width = width;
    info.height = height;
    info.scale = 1;
    info.crispness = std::min(m_look.crispness, 100u);
    const auto improve = [&](ID3D11ComputeShader* step) {
        run(step, m_picture_reader[at].Get(), at ^ 1u);
        at ^= 1u;
    };
    if (m_look.smooth_edges) improve(m_edges_shader.Get());
    if (enlarge) {
        info.across = static_cast<float>(width = new_width);
        info.down = static_cast<float>(height = new_height);
        improve(m_enlarge_shader.Get());
        info.width = width;
        info.height = height;
    }
    if (m_look.crispness != 0u) improve(m_crisp_shader.Get());
    return true;
}

bool D3d11Drawer::read_picture(const Picture& picture, const uint8_t* vram, std::vector<uint32_t>& out, uint32_t* width) {
    if (!is_inside(picture)) return false;
    upload_changes(vram);
    m_changed.set(); // as in show_picture()
    if (m_scene.is_open && m_scene.state.color_base == picture.start) finish_scene();
    CardPicture info = info_of(picture);
    size_t made = 0;
    if (!make_picture(info, made)) return false;
    const size_t size = size_t{info.width} * info.height;
    const D3D11_BOX box{0, 0, 0, static_cast<uint32_t>(size * 4u), 1, 1};
    m_context->CopySubresourceRegion(m_picture_out.Get(), 0, 0, 0, 0, m_picture[made].Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE data{};
    if (FAILED(m_context->Map(m_picture_out.Get(), 0, D3D11_MAP_READ, 0, &data))) return false;
    const auto* pixels = static_cast<const uint32_t*>(data.pData);
    out.assign(pixels, pixels + size);
    if (width) *width = info.width;
    m_context->Unmap(m_picture_out.Get(), 0);
    return true;
}

bool D3d11Drawer::Drawn::touches(uint32_t start, uint32_t end) const {
    if (stride == 0u) return start < right && end > left;
    if (end <= base + top * stride) return false;
    // The first row that does not end before `start`.
    uint32_t row = top;
    if (start >= base + top * stride + right) row = (start - base - right) / stride + 1u;
    return row <= bottom && base + row * stride + left < end;
}

void D3d11Drawer::add_drawn(const Drawn& area) {
    constexpr size_t kMost = 64;
    for (Drawn& d : m_drawn) {
        if (d.base != area.base || d.stride != area.stride) continue;
        if (d.stride == 0u && (d.left > area.right || area.left > d.right)) continue; // two separate pieces
        d.left = std::min(d.left, area.left);
        d.right = std::max(d.right, area.right);
        d.top = std::min(d.top, area.top);
        d.bottom = std::max(d.bottom, area.bottom);
        return;
    }
    if (m_drawn.size() == kMost) m_drawn.assign(1, {0, 0, 0, kVramSize, 0, 0});
    else m_drawn.push_back(area);
}

bool D3d11Drawer::was_drawn(uint32_t start, uint32_t end) const {
    return std::any_of(m_drawn.begin(), m_drawn.end(), [&](const Drawn& d) { return d.touches(start, end); });
}

std::shared_ptr<const MipLevel> D3d11Drawer::copy_texture(const Picture& picture, const uint8_t* vram) {
    uint32_t size = picture.width * picture.height;
    const uint32_t end = picture.start + picture.stride * (picture.height - 1u) +
                         std::max(picture.stride, picture.width * (picture.format == 3u ? 4u : 2u));
    if (size == 0u || end > kVramSize) return nullptr;
    bool news = false, sharp = false;
    for (uint32_t block = picture.start / kBlock; block <= (end - 1u) / kBlock; ++block) {
        news |= m_news[block];
        sharp |= m_sharp[block];
    }
    if (!sharp && !(news && was_drawn(picture.start, end))) return nullptr;
    if (const uint32_t scene = m_scene.state.color_base; m_scene.is_open && scene < end && picture.start < scene + kSceneSize) finish_scene();
    upload_changes(vram);
    if (auto last = m_last_copy.lock(); last && m_last_changes == m_changes && m_last_picture == picture && m_places.contains(last.get())) {
        return last;
    }
    // As sharp as it was drawn, if that is not too large.
    uint32_t times = m_scale;
    while (times > 1u && (m_scale % times != 0u || size * times * times > kCopyTexels)) --times;
    size *= times * times;
    // The place of an older one that nobody needs any more: only m_copies and m_places still know it.
    uint32_t place = 0;
    const auto old = std::find_if(m_copies.begin(), m_copies.end(), [&](const auto& mip) {
        return mip.use_count() == 2 && mip->width * mip->height == size;
    });
    if (old != m_copies.end()) {
        place = m_places.at(old->get()).second;
        m_places.erase(old->get());
        m_copies.erase(old);
    } else {
        if (size > kTexels - m_texels_used) return nullptr;
        place = m_texels_used;
        m_texels_used += size;
    }
    CardPicture info = info_of(picture);
    info.from_pixels = place;
    info.crispness = times;
    m_context->UpdateSubresource(m_picture_info.Get(), 0, nullptr, &info, 0, 0);
    // What is read must not be bound for writing, and the other way around.
    ID3D11ShaderResourceView* const nothing[3]{};
    m_context->PSSetShaderResources(0, 3, nothing);
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    m_context->CSSetUnorderedAccessViews(0, 1, m_texels_writer.GetAddressOf(), nullptr);
    ID3D11ShaderResourceView* const sources[2] = {m_vram_reader.Get(), m_full_colors_reader.Get()};
    m_context->CSSetShader(m_texture_shader[m_smooth].Get(), nullptr, 0);
    m_context->CSSetConstantBuffers(0, 1, m_picture_info.GetAddressOf());
    m_context->CSSetShaderResources(0, 2, sources);
    m_context->Dispatch((picture.width * times + 7u) / 8u, (picture.height * times + 7u) / 8u, 1);
    m_context->CSSetShaderResources(0, 2, nothing);
    ID3D11UnorderedAccessView* const none = nullptr;
    m_context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    auto mip = std::make_shared<MipLevel>();
    mip->width = picture.width * times;
    mip->height = picture.height * times;
    mip->times = times;
    m_copies.push_back(mip);
    m_places[mip.get()] = {mip, place};
    m_last_picture = picture;
    m_last_copy = mip;
    m_last_changes = m_changes;
    return mip;
}

void D3d11Drawer::read_textures() {
    for (const auto& mip : m_copies) {
        if (mip.use_count() == 2 || !mip->rgba.empty()) continue;
        const uint32_t size = mip->width * mip->height, place = m_places.at(mip.get()).second;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = size * 4u;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> out;
        mip->rgba.assign(size, 0);
        if (FAILED(m_device->CreateBuffer(&desc, nullptr, &out))) continue;
        const D3D11_BOX box{place * 4u, 0, 0, (place + size) * 4u, 1, 1};
        m_context->CopySubresourceRegion(out.Get(), 0, 0, 0, 0, m_texels.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE data{};
        if (FAILED(m_context->Map(out.Get(), 0, D3D11_MAP_READ, 0, &data))) continue;
        std::memcpy(mip->rgba.data(), data.pData, size * size_t{4});
        m_context->Unmap(out.Get(), 0);
    }
}

TextureCheck D3d11Drawer::check_textures() {
    TextureCheck check;
    if (m_texels_used == 0u) return check;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = m_texels_used * 4u;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> out;
    if (FAILED(m_device->CreateBuffer(&desc, nullptr, &out))) return check;
    const D3D11_BOX box{0, 0, 0, m_texels_used * 4u, 1, 1};
    m_context->CopySubresourceRegion(out.Get(), 0, 0, 0, 0, m_texels.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE data{};
    if (FAILED(m_context->Map(out.Get(), 0, D3D11_MAP_READ, 0, &data))) return check;
    const std::span texels(static_cast<const uint32_t*>(data.pData), m_texels_used);
    for (const auto& [key, held] : m_places) {
        const auto& [mip, place] = held;
        // Those that the card has made itself have nothing to be compared with.
        if (!mip->rgba.empty()) compare_texture(texels.subspan(place, mip->rgba.size()), mip, place, check);
    }
    m_context->Unmap(out.Get(), 0);
    return check;
}

/// Makes the texture memory empty. The CPU gets what only the card has.
void D3d11Drawer::forget_textures() {
    read_textures();
    m_copies.clear();
    m_places.clear();
    m_texels_used = 0;
}

void D3d11Drawer::read_back(uint32_t start, uint32_t end, uint8_t* vram) {
    if (!was_drawn(start, end)) return;
    const uint32_t last = std::min(kBlocks, (end + kBlock - 1u) / kBlock);
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    std::bitset<kBlocks> wanted;
    for (uint32_t block = start / kBlock; block < last; ++block) {
        if (!m_news[block]) continue;
        wanted[block] = true;
        if (!runs.empty() && runs.back().second == block * kBlock) runs.back().second += kBlock;
        else runs.emplace_back(block * kBlock, (block + 1u) * kBlock);
        m_news[block] = false;
    }
    if (runs.empty()) return;
    // Whole blocks come back, and in them may be something that others have written since, with or without telling.
    // The other blocks can wait until something is drawn: comparing all of them took a tenth of the time of Midnight Club 3.
    upload_blocks(vram, wanted);
    // Programs see the copy from the middle of the pixels.
    const uint32_t copy = (m_scale / 2u * m_scale + m_scale / 2u) * kVramSize;
    for (const auto& [from, to] : runs) {
        const D3D11_BOX box{copy + from, 0, 0, copy + to, 1, 1};
        m_context->CopySubresourceRegion(m_vram_out.Get(), 0, from, 0, 0, m_vram.Get(), 0, &box);
    }
    D3D11_MAPPED_SUBRESOURCE data{};
    if (FAILED(m_context->Map(m_vram_out.Get(), 0, D3D11_MAP_READ, 0, &data))) return;
    for (const auto& [from, to] : runs) {
        std::memcpy(vram + from, static_cast<const uint8_t*>(data.pData) + from, to - from);
        std::memcpy(m_known.data() + from, vram + from, to - from);
    }
    m_context->Unmap(m_vram_out.Get(), 0);
    if (m_news.none()) m_drawn.clear();
}

/// False when there is no room left.
bool D3d11Drawer::place_texture(const std::shared_ptr<const MipLevel>& mip, uint32_t& at) {
    if (const auto known = m_places.find(mip.get()); known != m_places.end()) {
        at = known->second.second;
        return true;
    }
    const auto size = static_cast<uint32_t>(mip->rgba.size());
    if (size == 0u) return false;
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
        c.mip_times[level] = mip->times;
        c.mip_height[level] = mip->height;
    }
    m_states.push_back(c);
    return true;
}

CardShape D3d11Drawer::card_shape(const Shape& shape, uint32_t state) const {
    const DrawState& s = *shape.state;
    CardShape c;
    c.kind = static_cast<uint32_t>(shape.kind);
    c.state = state;
    c.x0 = shape.x0;
    c.y0 = shape.y0;
    c.x1 = shape.x1;
    c.y1 = shape.y1;
    c.rows_down = shape.rows_down;
    c.columns_back = shape.columns_back;
    c.flags = (shape.finish_color ? 1u : 0u) | (shape.sampling.per_pixel ? 2u : 0u);
    c.level = shape.sampling.level;
    c.gradient = shape.sampling.gradient;
    for (size_t i = 0; i < 3u; ++i) c.v[i] = values_of(shape.v[i]);
    const ScreenVertex &a = shape.v[0], &b = shape.v[1];
    if (s.textured && !s.clearing && (shape.kind == Shape::Kind::Triangle || shape.kind == Shape::Kind::Sprite)) {
        const TexturePlanes texture = texture_planes_of(shape);
        c.texture = texture.planes;
        c.unit = texture.unit;
        if (texture.from_right) c.flags |= 4u;
    }
    switch (shape.kind) {
    case Shape::Kind::Triangle:
        {
            static constexpr std::array<size_t, 9> kPlaces{0, 1, 2, 3, 8, 9, 10, 11, 7};
            const auto planes = planes_of(shape);
            for (size_t i = 0; i < planes.size(); ++i) {
                c.v[0][kPlaces[i]] = std::bit_cast<float>(planes[i].base);
                c.v[1][kPlaces[i]] = std::bit_cast<float>(planes[i].kx);
                c.v[2][kPlaces[i]] = std::bit_cast<float>(planes[i].ky);
            }
        }
        c.inv_area = 1.0f / ((shape.v[2].x - a.x) * (b.y - a.y) - (shape.v[2].y - a.y) * (b.x - a.x));
        break;
    default: break;
    }
    return c;
}

/// Turns the queue into what the card gets. Several threads do that, each for its own part.
void D3d11Drawer::make_shapes() {
    constexpr size_t kWorthSharing = 256;
    const bool lines = std::any_of(m_queue.begin(), m_queue.end(), [](const auto& item) { return item.first->kind == Shape::Kind::Line; });
    if (!lines) {
        m_shapes.resize(m_queue.size());
        m_pool.share(m_queue.size(), kWorthSharing, [&](size_t first, size_t end) {
            for (size_t i = first; i < end; ++i) m_shapes[i] = card_shape(*m_queue[i].first, m_queue[i].second);
        });
    } else {
        m_shapes.clear();
        for (const auto& [shape, state] : m_queue) {
            CardShape c = card_shape(*shape, state);
            if (shape->kind != Shape::Kind::Line) {
                m_shapes.push_back(c);
                continue;
            }
            c.kind = static_cast<uint32_t>(Shape::Kind::Point);
            line_pixels(*shape, shape->y0, shape->y1, m_line);
            for (const LinePixel& pixel : m_line) {
                c.x0 = c.x1 = pixel.x;
                c.y0 = c.y1 = pixel.y;
                std::copy(pixel.values.begin(), pixel.values.end(), c.v[0].begin());
                m_shapes.push_back(c);
            }
        }
    }
    m_queue.clear();
}

bool D3d11Drawer::draw_lists() {
    make_shapes();
    if (m_shapes.empty()) {
        m_states.clear();
        return true;
    }
    constexpr size_t kLeastRoom = 16384;
    uint32_t first_shape = 0, first_state = 0;
    if (!m_state_buffer.append(m_device.Get(), m_context.Get(), m_states, first_state, kLeastRoom)) return false;
    for (CardShape& shape : m_shapes) shape.state += first_state;
    if (!m_shape_buffer.append(m_device.Get(), m_context.Get(), m_shapes, first_shape, kLeastRoom)) return false;
    const Batch batch{first_shape, static_cast<float>(kViewSize), static_cast<float>(kViewSize), m_scale, std::clamp(m_look.clear_textures, 1u, 16u)};
    m_context->UpdateSubresource(m_batch.Get(), 0, nullptr, &batch, 0, 0);
    const auto side = static_cast<float>(kViewSize * m_scale);
    const D3D11_VIEWPORT view{0, 0, side, side, 0, 1};
    ID3D11ShaderResourceView* const lists[] = {m_shape_buffer.view(), m_state_buffer.view(), m_texels_view.Get()};
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_vertex_shader.Get(), nullptr, 0);
    m_context->VSSetConstantBuffers(0, 1, m_batch.GetAddressOf());
    m_context->VSSetShaderResources(0, 1, lists);
    m_context->PSSetShader(m_pixel_shader[m_smooth].Get(), nullptr, 0);
    m_context->PSSetConstantBuffers(0, 1, m_batch.GetAddressOf());
    m_context->PSSetShaderResources(0, 3, lists);
    m_context->RSSetState(m_no_culling.Get());
    m_context->RSSetViewports(1, &view);
    ID3D11UnorderedAccessView* const memory[2] = {m_vram_view.Get(), m_full_colors_view.Get()};
    m_context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, m_smooth ? 2 : 1, memory, nullptr);
    m_context->DrawInstanced(6, static_cast<uint32_t>(m_shapes.size()), 0, 0);
    m_shapes.clear();
    m_states.clear();
    return true;
}

void D3d11Drawer::add_to_scene(const Shape& shape) {
    const DrawState& s = *shape.state;
    const bool writes_depth = s.target.depth && s.z_test && !s.clearing && (s.regs[0xE7] & 1u) == 0u;
    if (m_was_shaded || shape.rows_down != 0 || shape.kind != Shape::Kind::Triangle || !writes_depth || s.eye.depth_part == 0.0f) return;
    if (!m_scene.is_open) m_scene = {true, m_states.back(), s.eye, shape.x0, shape.y0, shape.x1, shape.y1};
    m_scene.x0 = std::min(m_scene.x0, shape.x0);
    m_scene.y0 = std::min(m_scene.y0, shape.y0);
    m_scene.x1 = std::max(m_scene.x1, shape.x1);
    m_scene.y1 = std::max(m_scene.y1, shape.y1);
    // Programs often light only some of their things. The others are in the same light.
    if (s.eye == m_scene.eye && (m_scene.sun == std::array<float, 3>{} || (s.sun_is_set && !m_scene.sun_is_set))) {
        m_scene.sun = s.sun;
        m_scene.sun_is_set = s.sun_is_set;
    }
}

/// Speed, lives and other flat things come on top of a scene, or something else begins.
bool D3d11Drawer::ends_scene(const DrawState& next) const {
    if (next.clearing) return (next.regs[0xD3] & 0x400u) != 0u;
    return (next.through && !next.z_test) || (next.regs[0x9C] & 0x1FFFF0u) != m_scene.state.color_base;
}

void D3d11Drawer::finish_scene() {
    m_scene.is_open = false;
    ++m_changes;
    // Small ones are mirrors and pictures for reflections, which a program makes in between.
    const int32_t left = std::max(m_scene.x0, 0), top = std::max(m_scene.y0, 0);
    const uint32_t shadows = m_scene.sun == std::array<float, 3>{} ? 0u : std::min(m_look.shadows, 100u);
    const bool shades = m_look.shaded_corners != 0u || shadows != 0u, glows = m_look.glow != 0u;
    if ((!shades && !glows) || m_scene.x1 - left < 200 || m_scene.y1 - top < 100) return;
    const Eye& eye = m_scene.eye;
    Shading info{eye.focal_x, eye.focal_y, eye.center_x, eye.center_y, eye.depth_far, eye.depth_part,
                 static_cast<float>(std::min(m_look.shaded_corners, 100u)) / 100.0f, static_cast<float>(std::min(m_look.glow, 100u)) / 100.0f,
                 static_cast<uint32_t>(left) * m_scale, static_cast<uint32_t>(top) * m_scale,
                 static_cast<uint32_t>(m_scene.x1 - left + 1) * m_scale, static_cast<uint32_t>(m_scene.y1 - top + 1) * m_scale,
                 m_scene.sun, static_cast<float>(shadows) / 100.0f};
    const uint32_t cell = kGlowCell * m_scale;
    info.glow_width = (info.width + cell - 1u) / cell;
    info.glow_height = (info.height + cell - 1u) / cell;
    if (const size_t size = size_t{info.width} * info.height; shades && size > m_shades_room) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<uint32_t>(size * 4u);
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = 4;
        ComPtr<ID3D11Buffer> buffer;
        m_shades_room = 0;
        if (FAILED(m_device->CreateBuffer(&desc, nullptr, &buffer)) ||
            FAILED(m_device->CreateUnorderedAccessView(buffer.Get(), nullptr, m_shades_view.ReleaseAndGetAddressOf()))) {
            return;
        }
        m_shades_room = size;
    }
    if (!m_scene_buffer.fill(m_device.Get(), m_context.Get(), std::vector{m_scene.state})) return;
    m_was_shaded = true;
    const Batch batch{0, 0, 0, m_scale};
    m_context->UpdateSubresource(m_batch.Get(), 0, nullptr, &batch, 0, 0);
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11Buffer* const constants[2] = {m_batch.Get(), m_shading.Get()};
    ID3D11ShaderResourceView* const list = m_scene_buffer.view();
    ID3D11UnorderedAccessView* const memory[4] = {m_vram_view.Get(), m_full_colors_view.Get(), m_shades_view.Get(), m_glow_view.Get()};
    m_context->CSSetConstantBuffers(0, 2, constants);
    m_context->CSSetShaderResources(1, 1, &list);
    m_context->CSSetUnorderedAccessViews(0, 4, memory, nullptr);
    const auto run = [&](ID3D11ComputeShader* step, uint32_t width, uint32_t height) {
        m_context->UpdateSubresource(m_shading.Get(), 0, nullptr, &info, 0, 0);
        m_context->CSSetShader(step, nullptr, 0);
        m_context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
    };
    if (shades) {
        run(m_shade_shader[m_smooth].Get(), info.width, info.height);
        run(m_apply_shader[m_smooth].Get(), info.width, info.height);
    }
    if (glows) {
        run(m_bright_shader[m_smooth].Get(), info.glow_width, info.glow_height);
        info.across = 1;
        run(m_blur_shader.Get(), info.glow_width, info.glow_height);
        info.across = 0;
        info.down = 1;
        run(m_blur_shader.Get(), info.glow_width, info.glow_height);
        run(m_glow_shader[m_smooth].Get(), info.width, info.height);
    }
    ID3D11UnorderedAccessView* const none[4]{};
    ID3D11ShaderResourceView* const nothing = nullptr;
    m_context->CSSetUnorderedAccessViews(0, 4, none, nullptr);
    m_context->CSSetShaderResources(1, 1, &nothing);
}

bool D3d11Drawer::draw(const Shape* shapes, size_t count, uint32_t depth_width, const uint8_t* vram) {
    upload_changes(vram);
    m_queue.clear();
    m_states.clear();
    const DrawState* state = nullptr;
    for (const Shape& shape : std::span(shapes, count)) {
        if (shape.state != state) {
            state = shape.state;
            if (m_scene.is_open && ends_scene(*state)) {
                draw_lists();
                finish_scene();
            }
            if (state->clearing && state->target.depth && (state->regs[0xD3] & 0x400u) != 0u) m_was_shaded = false;
            if (!add_state(*state, depth_width)) {
                // No room for its textures: finish what uses the others, then start again.
                draw_lists();
                m_states.clear();
                forget_textures();
                add_state(*state, depth_width);
            }
        }
        m_queue.emplace_back(&shape, static_cast<uint32_t>(m_states.size() - 1u));
        if (looks_change_scenes()) add_to_scene(shape);
    }
    ++m_changes;
    if (!draw_lists()) return false;
    const auto touch = [&](uint32_t start, uint32_t end) {
        for (uint32_t b = start / kBlock; b < std::min(kBlocks, (end + kBlock - 1u) / kBlock); ++b) {
            m_news[b] = true;
            m_sharp[b] = m_scale > 1u;
        }
    };
    int32_t top = shapes[0].first_row(), bottom = shapes[0].last_row();
    int32_t left = shapes[0].x0 - shapes[0].columns_back, right = shapes[0].x1 - shapes[0].columns_back;
    for (const Shape& shape : std::span(shapes, count)) {
        top = std::min(top, shape.first_row());
        bottom = std::max(bottom, shape.last_row());
        left = std::min(left, shape.x0 - shape.columns_back);
        right = std::max(right, shape.x1 - shape.columns_back);
    }
    left = std::max(left, 0);
    top = std::max(top, 0);
    if (right < left || bottom < top) return true;
    const auto y0 = static_cast<uint32_t>(top), y1 = static_cast<uint32_t>(bottom);
    const uint32_t color = state->regs[0x9C] & 0x1FFFF0u, stride = state->target.color_stride;
    const uint32_t bytes = state->target.format == 3u ? 4u : 2u;
    const uint32_t from = static_cast<uint32_t>(left) * bytes, to = (static_cast<uint32_t>(right) + 1u) * bytes;
    touch(color + y0 * stride, color + std::max((y1 + 1u) * stride, y1 * stride + to));
    if (to <= stride) add_drawn({color, stride, from, to, y0, y1});
    else add_drawn({0, 0, color + y0 * stride, color + y1 * stride + to, 0, 0});
    for (const Shape& shape : std::span(shapes, count)) {
        if (shape.state->target.depth) {
            state = shape.state;
            // Depth is stored in another order, but stays inside of these blocks, see GuestMemory::vram_mirror_block().
            const uint32_t block = depth_width ? std::bit_ceil(depth_width * 16u) : 0x800u, base = state->regs[0x9E] & 0x1FFFF0u;
            const uint32_t start = (base + y0 * state->target.depth_stride) & ~(block - 1u);
            const uint32_t row = std::max(state->target.depth_stride, 2048u); // columns past the width are in the next rows
            const uint32_t end = (base + y1 * state->target.depth_stride + row + block - 1u) & ~(block - 1u);
            touch(start, end);
            add_drawn({0, 0, start, end, 0, 0});
            break;
        }
    }
    return true;
}

} // namespace

std::unique_ptr<ShapeDrawer> make_shape_drawer(std::string& problem, const std::filesystem::path& shaders) {
    auto drawer = std::make_unique<D3d11Drawer>();
    if (!drawer->start(problem, shaders)) return nullptr;
    return drawer;
}

} // namespace anypsp::gpu

#else

namespace anypsp::gpu {

std::unique_ptr<ShapeDrawer> make_shape_drawer(std::string& problem, const std::filesystem::path&) {
    problem = "only written for Windows so far";
    return nullptr;
}

} // namespace anypsp::gpu

#endif
