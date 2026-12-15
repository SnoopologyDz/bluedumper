#include "texture_cache.hpp"

#include <wincodec.h>
#include <objbase.h>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if __has_include(<stb/stb_image.h>)
#include <stb/stb_image.h>
#elif __has_include("../../vendor/stb/stb_image.h")
#include "../../vendor/stb/stb_image.h"
#elif __has_include("stb_image.h")
#include "stb_image.h"
#else
#include "../../vendor/stb/stb_image.h"
#endif

#include <fstream>
#include <vector>
#include <cmath>
#include <algorithm>
#include <filesystem>

namespace BlueDump::Graphics
{
    namespace
    {
        std::string SanitizeCacheKey(const std::string& key)
        {
            std::string safe;
            safe.reserve(key.size());
            for (char ch : key)
            {
                if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' ||
                    ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
                {
                    safe.push_back('_');
                }
                else
                {
                    safe.push_back(ch);
                }
            }
            return safe;
        }

        const char* DetectImageExtension(const uint8_t* data, size_t size)
        {
            if (size >= 4 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47)
                return ".png";
            if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)
                return ".jpg";
            if (size >= 12 && data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F' &&
                data[8] == 'W' && data[9] == 'E' && data[10] == 'B' && data[11] == 'P')
                return ".webp";
            if (size >= 4 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' && data[3] == '8')
                return ".gif";
            if (size >= 2 && data[0] == 'B' && data[1] == 'M')
                return ".bmp";
            return ".bin";
        }

        bool DecodeWithWIC(const void* buffer, size_t bufferSize, std::vector<uint8_t>& outRgba, int& outWidth, int& outHeight)
        {
            if (!buffer || bufferSize == 0 || bufferSize > 64 * 1024 * 1024)
                return false;

            HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            bool didCoInit = (coHr == S_OK || coHr == S_FALSE);
            if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE)
                return false;

            bool success = false;
            {
                ComPtr<IWICImagingFactory> factory;
                HRESULT hr = CoCreateInstance(
                    CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
                if (SUCCEEDED(hr) && factory)
                {
                    ComPtr<IWICStream> stream;
                    hr = factory->CreateStream(&stream);
                    if (SUCCEEDED(hr) && stream)
                    {
                        hr = stream->InitializeFromMemory(
                            const_cast<BYTE*>(static_cast<const BYTE*>(buffer)),
                            static_cast<DWORD>(bufferSize));
                        if (SUCCEEDED(hr))
                        {
                            ComPtr<IWICBitmapDecoder> decoder;
                            hr = factory->CreateDecoderFromStream(
                                stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
                            if (SUCCEEDED(hr) && decoder)
                            {
                                ComPtr<IWICBitmapFrameDecode> frame;
                                hr = decoder->GetFrame(0, &frame);
                                if (SUCCEEDED(hr) && frame)
                                {
                                    UINT w = 0, h = 0;
                                    if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096)
                                    {
                                        ComPtr<IWICFormatConverter> converter;
                                        hr = factory->CreateFormatConverter(&converter);
                                        if (SUCCEEDED(hr) && converter)
                                        {
                                            hr = converter->Initialize(
                                                frame.Get(),
                                                GUID_WICPixelFormat32bppRGBA,
                                                WICBitmapDitherTypeNone,
                                                nullptr,
                                                0.0,
                                                WICBitmapPaletteTypeMedianCut);
                                            if (SUCCEEDED(hr))
                                            {
                                                outRgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                                                hr = converter->CopyPixels(
                                                    nullptr,
                                                    w * 4,
                                                    static_cast<UINT>(outRgba.size()),
                                                    outRgba.data());
                                                if (SUCCEEDED(hr))
                                                {
                                                    outWidth = static_cast<int>(w);
                                                    outHeight = static_cast<int>(h);
                                                    success = true;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if (didCoInit)
                CoUninitialize();

            return success;
        }
    }
    TextureCache::TextureCache() = default;

    TextureCache::~TextureCache()
    {
        Shutdown();
    }

    bool TextureCache::Initialize(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        if (!device) return false;

        m_device = device;
        m_context = context;

        return CreateDefaultIcon();
    }

    void TextureCache::Shutdown()
    {
        std::unique_lock<std::shared_mutex> lock(m_mutex);
        m_cache.clear();
        m_defaultTexture.Reset();
        m_defaultSRV.Reset();
        m_device = nullptr;
        m_context = nullptr;
    }

    bool TextureCache::CreateDefaultIcon()
    {
        if (!m_device) return false;

        // Generate high-resolution 64x64 obsidian/cyber procedural icon
        constexpr int ICON_SIZE = 64;
        std::vector<uint32_t> pixels(ICON_SIZE * ICON_SIZE);

        for (int y = 0; y < ICON_SIZE; ++y)
        {
            for (int x = 0; x < ICON_SIZE; ++x)
            {
                float nx = (static_cast<float>(x) + 0.5f) / static_cast<float>(ICON_SIZE);
                float ny = (static_cast<float>(y) + 0.5f) / static_cast<float>(ICON_SIZE);

                // Rounded box SDF
                float px = (nx - 0.5f) * 2.0f;
                float py = (ny - 0.5f) * 2.0f;
                float r = 0.25f; // Corner radius
                float qx = std::abs(px) - (1.0f - r);
                float qy = std::abs(py) - (1.0f - r);
                float d = (std::min)((std::max)(qx, qy), 0.0f) +
                          std::sqrt((std::max)(qx, 0.0f) * (std::max)(qx, 0.0f) +
                                    (std::max)(qy, 0.0f) * (std::max)(qy, 0.0f)) - r;

                uint8_t rCol = 0, gCol = 0, bCol = 0, aCol = 0;

                if (d < 0.0f)
                {
                    // Card body: Obsidian dark gradient (#0e121d -> #1a1733)
                    float grad = (nx + ny) * 0.5f;
                    rCol = static_cast<uint8_t>(14 + grad * 12);
                    gCol = static_cast<uint8_t>(18 + grad * 5);
                    bCol = static_cast<uint8_t>(29 + grad * 22);
                    aCol = 255;

                    // Subtle glowing border
                    if (d > -0.08f)
                    {
                        // Cyber violet border (#8b5cf6)
                        rCol = static_cast<uint8_t>(139);
                        gCol = static_cast<uint8_t>(92);
                        bCol = static_cast<uint8_t>(246);
                        aCol = 240;
                    }

                    // Stylized Cyber Cube / Package Emblem in center
                    float cx = (nx - 0.5f) * 64.0f;
                    float cy = (ny - 0.5f) * 64.0f;
                    float distCenter = std::sqrt(cx * cx + cy * cy);

                    // Central diamond / hexagon
                    float hexD = std::abs(cx) * 0.866f + std::abs(cy) * 0.5f;
                    if (hexD < 12.0f && std::abs(cy) < 12.0f)
                    {
                        // Neon Cyan / Violet gradient (#06b6d4 to #a855f7)
                        float t = (cx + 12.0f) / 24.0f;
                        rCol = static_cast<uint8_t>(6 + t * 162);
                        gCol = static_cast<uint8_t>(182 - t * 97);
                        bCol = static_cast<uint8_t>(212 + t * 35);
                        aCol = 255;

                        // Inner dot
                        if (distCenter < 3.5f)
                        {
                            rCol = 255; gCol = 255; bCol = 255;
                        }
                    }
                }
                else if (d < 0.05f)
                {
                    // Antialiased outer rim
                    float alpha = 1.0f - (d / 0.05f);
                    rCol = 139; gCol = 92; bCol = 246;
                    aCol = static_cast<uint8_t>(alpha * 120.0f);
                }

                pixels[y * ICON_SIZE + x] = (static_cast<uint32_t>(aCol) << 24) |
                                            (static_cast<uint32_t>(bCol) << 16) |
                                            (static_cast<uint32_t>(gCol) << 8)  |
                                             static_cast<uint32_t>(rCol);
            }
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = ICON_SIZE;
        desc.Height = ICON_SIZE;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = pixels.data();
        initData.SysMemPitch = ICON_SIZE * 4;

        HRESULT hr = m_device->CreateTexture2D(&desc, &initData, &m_defaultTexture);
        if (FAILED(hr)) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = desc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;

        hr = m_device->CreateShaderResourceView(m_defaultTexture.Get(), &srvDesc, &m_defaultSRV);
        return SUCCEEDED(hr);
    }

    void TextureCache::SetDiskCacheDirectory(const std::string& dir)
    {
        std::unique_lock<std::shared_mutex> lock(m_mutex);
        m_diskCacheDir = dir;
    }

    bool TextureCache::LoadFromDiskCache(const std::string& key)
    {
        if (key.empty() || !m_device)
            return false;

        if (Has(key))
            return true;

        std::string cacheDir;
        {
            std::shared_lock<std::shared_mutex> lock(m_mutex);
            cacheDir = m_diskCacheDir;
        }
        if (cacheDir.empty())
            return false;

        const std::string safeKey = SanitizeCacheKey(key);
        const std::filesystem::path baseDir(cacheDir);
        static const char* kExtensions[] = { ".png", ".webp", ".jpg", ".jpeg", ".bmp", ".gif", ".bin" };
        for (const char* ext : kExtensions)
        {
            std::error_code ec;
            std::filesystem::path candidate = baseDir / (safeKey + ext);
            if (std::filesystem::exists(candidate, ec) && std::filesystem::is_regular_file(candidate, ec))
            {
                if (LoadFromFile(key, candidate.wstring()))
                    return true;
            }
        }
        return false;
    }

    bool TextureCache::LoadFromMemory(const std::string& key, const void* buffer, size_t bufferSize, bool saveToDiskCache)
    {
        if (key.empty() || !buffer || bufferSize == 0 || !m_device)
        {
            return false;
        }

        // Check if already present
        {
            std::shared_lock<std::shared_mutex> readLock(m_mutex);
            auto it = m_cache.find(key);
            if (it != m_cache.end() && it->second.isValid)
            {
                return true;
            }
        }

        bool result = false;

        // Decode image memory buffer via stb_image (PNG, JPG, GIF, BMP, TGA)
        int width = 0;
        int height = 0;
        int channels = 0;
        stbi_uc* decodedPixels = stbi_load_from_memory(
            reinterpret_cast<const stbi_uc*>(buffer),
            static_cast<int>(bufferSize),
            &width,
            &height,
            &channels,
            STBI_rgb_alpha // Force 4 channels RGBA
        );

        if (decodedPixels && width > 0 && height > 0)
        {
            result = LoadFromRGBA8(key, decodedPixels, width, height);
            stbi_image_free(decodedPixels);
        }
        else
        {
            if (decodedPixels) stbi_image_free(decodedPixels);

            // Fallback to Windows WIC (supports WEBP, ICO, etc. when codec is available)
            std::vector<uint8_t> wicRgba;
            int wicW = 0;
            int wicH = 0;
            if (DecodeWithWIC(buffer, bufferSize, wicRgba, wicW, wicH))
            {
                result = LoadFromRGBA8(key, wicRgba.data(), wicW, wicH);
            }
        }

        if (result && saveToDiskCache)
        {
            std::string cacheDir;
            {
                std::shared_lock<std::shared_mutex> lock(m_mutex);
                cacheDir = m_diskCacheDir;
            }
            if (!cacheDir.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(cacheDir, ec);
                const char* ext = DetectImageExtension(static_cast<const uint8_t*>(buffer), bufferSize);
                std::filesystem::path outPath = std::filesystem::path(cacheDir) / (SanitizeCacheKey(key) + ext);
                std::ofstream outFile(outPath, std::ios::binary | std::ios::trunc);
                if (outFile.is_open())
                {
                    outFile.write(static_cast<const char*>(buffer), static_cast<std::streamsize>(bufferSize));
                }
            }
        }

        return result;
    }

    bool TextureCache::LoadFromRGBA8(const std::string& key, const void* pixelData, int width, int height)
    {
        if (key.empty() || !pixelData || width <= 0 || height <= 0 || !m_device)
        {
            return false;
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = 0;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = pixelData;
        initData.SysMemPitch = static_cast<UINT>(width * 4);

        ComPtr<ID3D11Texture2D> texture;
        HRESULT hr = m_device->CreateTexture2D(&desc, &initData, &texture);
        if (FAILED(hr)) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = desc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0;
        srvDesc.Texture2D.MipLevels = 1;

        ComPtr<ID3D11ShaderResourceView> srv;
        hr = m_device->CreateShaderResourceView(texture.Get(), &srvDesc, &srv);
        if (FAILED(hr)) return false;

        CachedTexture entry{};
        entry.texture = texture;
        entry.srv = srv;
        entry.width = width;
        entry.height = height;
        entry.channels = 4;
        entry.isValid = true;

        // Insert into cache under lock
        {
            std::unique_lock<std::shared_mutex> writeLock(m_mutex);
            m_cache[key] = entry;
        }

        return true;
    }

    bool TextureCache::LoadFromFile(const std::string& key, const std::wstring& filePath)
    {
        std::ifstream file(filePath, std::ios::binary | std::ios::ate);
        if (!file.is_open()) return false;

        std::streamsize size = file.tellg();
        if (size <= 0) return false;
        file.seekg(0, std::ios::beg);

        std::vector<char> buffer(static_cast<size_t>(size));
        if (!file.read(buffer.data(), size))
        {
            return false;
        }

        return LoadFromMemory(key, buffer.data(), buffer.size(), false);
    }

    ID3D11ShaderResourceView* TextureCache::Get(const std::string& key) const
    {
        std::shared_lock<std::shared_mutex> lock(m_mutex);
        auto it = m_cache.find(key);
        if (it != m_cache.end() && it->second.isValid)
        {
            return it->second.srv.Get();
        }
        return m_defaultSRV.Get();
    }

    ID3D11ShaderResourceView* TextureCache::GetExact(const std::string& key) const
    {
        std::shared_lock<std::shared_mutex> lock(m_mutex);
        auto it = m_cache.find(key);
        if (it != m_cache.end() && it->second.isValid)
        {
            return it->second.srv.Get();
        }
        return nullptr;
    }

    bool TextureCache::Has(const std::string& key) const
    {
        std::shared_lock<std::shared_mutex> lock(m_mutex);
        auto it = m_cache.find(key);
        return (it != m_cache.end() && it->second.isValid);
    }

    bool TextureCache::GetDimensions(const std::string& key, int& outWidth, int& outHeight) const
    {
        std::shared_lock<std::shared_mutex> lock(m_mutex);
        auto it = m_cache.find(key);
        if (it != m_cache.end() && it->second.isValid)
        {
            outWidth = it->second.width;
            outHeight = it->second.height;
            return true;
        }
        outWidth = 64;
        outHeight = 64;
        return false;
    }

    bool TextureCache::Remove(const std::string& key)
    {
        std::unique_lock<std::shared_mutex> lock(m_mutex);
        return m_cache.erase(key) > 0;
    }

    void TextureCache::Clear()
    {
        std::unique_lock<std::shared_mutex> lock(m_mutex);
        m_cache.clear();
    }

    size_t TextureCache::Size() const
    {
        std::shared_lock<std::shared_mutex> lock(m_mutex);
        return m_cache.size();
    }
}
