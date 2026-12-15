#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <string>
#include <unordered_map>
#include <mutex>
#include <shared_mutex>
#include <vector>
#include <memory>

namespace BlueDump::Graphics
{
    using Microsoft::WRL::ComPtr;

    struct CachedTexture
    {
        ComPtr<ID3D11Texture2D>          texture;
        ComPtr<ID3D11ShaderResourceView> srv;
        int width = 0;
        int height = 0;
        int channels = 0;
        bool isValid = false;
    };

    class TextureCache
    {
    public:
        TextureCache();
        ~TextureCache();

        TextureCache(const TextureCache&) = delete;
        TextureCache& operator=(const TextureCache&) = delete;

        // Initialize with D3D11 device and create default fallback icon
        bool Initialize(ID3D11Device* device, ID3D11DeviceContext* context);
        void Shutdown();

        // Thread-safe loading: decodes PNG/JPEG/WEBP memory buffer and creates D3D11 texture
        bool LoadFromMemory(const std::string& key, const void* buffer, size_t bufferSize, bool saveToDiskCache = false);

        // Configure disk cache directory for app icons (default: "cache/icons")
        void SetDiskCacheDirectory(const std::string& dir);
        const std::string& GetDiskCacheDirectory() const { return m_diskCacheDir; }

        // Try loading an icon from the disk cache directory (checks .png, .webp, .jpg, .jpeg)
        bool LoadFromDiskCache(const std::string& key);

        // Thread-safe loading from raw RGBA8 pixels
        bool LoadFromRGBA8(const std::string& key, const void* pixelData, int width, int height);

        // Thread-safe loading from disk file
        bool LoadFromFile(const std::string& key, const std::wstring& filePath);

        // Retrieve SRV for rendering (returns default fallback icon if key not found)
        ID3D11ShaderResourceView* Get(const std::string& key) const;

        // Retrieve SRV or nullptr if not found
        ID3D11ShaderResourceView* GetExact(const std::string& key) const;

        // Check if texture exists in cache
        bool Has(const std::string& key) const;

        // Retrieve dimensions
        bool GetDimensions(const std::string& key, int& outWidth, int& outHeight) const;

        // Default placeholder icon SRV
        ID3D11ShaderResourceView* GetDefaultIcon() const { return m_defaultSRV.Get(); }

        // Cache eviction
        bool Remove(const std::string& key);
        void Clear();

        size_t Size() const;

    private:
        bool CreateDefaultIcon();

        ID3D11Device*        m_device = nullptr;
        ID3D11DeviceContext* m_context = nullptr;

        mutable std::shared_mutex m_mutex;
        std::unordered_map<std::string, CachedTexture> m_cache;
        std::string m_diskCacheDir = "cache/icons";

        // Default cyber fallback icon
        ComPtr<ID3D11Texture2D>          m_defaultTexture;
        ComPtr<ID3D11ShaderResourceView> m_defaultSRV;
    };
}
