#include "gpu/texture_files.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#ifdef _MSC_VER
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")
#endif
#endif

namespace anypsp::gpu {

namespace fs = std::filesystem;

namespace {
std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}
constexpr uint32_t kMostSize = 512u * TextureFiles::kMostTimes;
} // namespace

#ifdef _WIN32
namespace {
using Microsoft::WRL::ComPtr;

ComPtr<IWICImagingFactory> image_factory() {
    ComPtr<IWICImagingFactory> factory;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); // no harm if the thread has done it already
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    return factory;
}
} // namespace

static bool read_first_picture(IWICImagingFactory& factory, IWICBitmapDecoder& decoder, TextureImage& out) {
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(decoder.GetFrame(0, &frame)) || FAILED(frame->GetSize(&out.width, &out.height)) || out.width == 0u || out.height == 0u ||
        out.width > kMostSize || out.height > kMostSize || FAILED(factory.CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }
    out.rgba.resize(size_t{out.width} * out.height);
    return SUCCEEDED(converter->CopyPixels(nullptr, out.width * 4u, static_cast<UINT>(out.rgba.size() * 4u),
                                           reinterpret_cast<BYTE*>(out.rgba.data())));
}

bool read_png(const fs::path& path, TextureImage& out) {
    const auto factory = image_factory();
    ComPtr<IWICBitmapDecoder> decoder;
    return factory && SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
           read_first_picture(*factory.Get(), *decoder.Get(), out);
}

bool read_png(std::span<const uint8_t> file, TextureImage& out) {
    const auto factory = image_factory();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    return factory && !file.empty() && file.size() <= (16u << 20) && SUCCEEDED(factory->CreateStream(&stream)) &&
           SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(file.data()), static_cast<DWORD>(file.size()))) &&
           SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
           read_first_picture(*factory.Get(), *decoder.Get(), out);
}

bool write_png(const fs::path& path, const TextureImage& image) {
    if (image.rgba.size() != size_t{image.width} * image.height || image.rgba.empty()) return false;
    // PNG files of Windows have blue first.
    std::vector<uint32_t> bgra(image.rgba.size());
    std::transform(image.rgba.begin(), image.rgba.end(), bgra.begin(), [](uint32_t c) {
        return (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
    });
    const auto factory = image_factory();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    return factory && SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(image.width, image.height)) &&
           SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat32bppBGRA &&
           SUCCEEDED(frame->WritePixels(image.height, image.width * 4u, static_cast<UINT>(bgra.size() * 4u), reinterpret_cast<BYTE*>(bgra.data()))) &&
           SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}
#else
bool read_png(const fs::path&, TextureImage&) { return false; }
bool read_png(std::span<const uint8_t>, TextureImage&) { return false; }
bool write_png(const fs::path&, const TextureImage&) { return false; }
#endif

TextureFiles::TextureFiles(const fs::path& folder, bool save) : m_saved(folder / "saved"), m_save(save) {
    std::error_code error;
    for (fs::recursive_directory_iterator at(folder, fs::directory_options::skip_permission_denied, error), end; !error && at != end; at.increment(error)) {
        if (at->path() == m_saved) at.disable_recursion_pending();
        else if (lower(at->path().extension().string()) == ".png") m_files[lower(at->path().stem().string())] = at->path();
    }
    if (m_save) fs::create_directories(m_saved, error);
}

std::shared_ptr<const MipLevel> TextureFiles::find(const std::string& name, uint32_t width, uint32_t height) {
    const auto file = m_files.find(name);
    if (file == m_files.end()) return nullptr;
    TextureImage image;
    const bool is_read = read_png(file->second, image);
    const uint32_t times = image.width / width;
    if (!is_read || (times != 1u && times != 2u && times != kMostTimes) || image.width != width * times || image.height != height * times) {
        std::fprintf(stderr, "[anypsp] %s.png is not used: it has to be a PNG file with 1, 2 or 4 times %u x %u pixels\n", name.c_str(), width, height);
        m_files.erase(file);
        return nullptr;
    }
    auto mip = std::make_shared<MipLevel>();
    mip->width = image.width;
    mip->height = image.height;
    mip->times = times;
    mip->rgba = std::move(image.rgba);
    return mip;
}

void TextureFiles::save(const std::string& name, const MipLevel& texture) {
    const fs::path path = m_saved / (name + ".png");
    std::error_code error;
    if (!m_save || m_count >= kMostSaved || fs::exists(path, error)) return;
    if (!write_png(path, {texture.width, texture.height, texture.rgba})) {
        std::fprintf(stderr, "[anypsp] textures cannot be saved in %s\n", m_saved.string().c_str());
        m_save = false;
    }
    if (++m_count == kMostSaved) std::fprintf(stderr, "[anypsp] %zu textures are saved, the rest is left out\n", kMostSaved);
}

} // namespace anypsp::gpu
