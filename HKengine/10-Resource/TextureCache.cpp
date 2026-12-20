#include "TextureCache.h"

#include <unordered_map>

#include "10-Resource/ResourcePaths.h"
#include "13-Render/Core/Texture.h"

namespace
{
    std::unordered_map<std::string, std::weak_ptr<Texture>> g_textures;

    /**
     * @brief 指定キーの有効なキャッシュ要素を取得します。
     * @param[in] _key 検索するキャッシュキーです。
     * @return 有効な共有Texture、未登録または期限切れならnullptrです。
     */
    std::shared_ptr<Texture> FindCachedTexture(const std::string& _key)
    {
        const auto found = g_textures.find(_key);
        if (found == g_textures.end())
        {
            return nullptr;
        }
        return found->second.lock();
    }
}

std::shared_ptr<Texture> TextureCache::GetOrLoad(const std::filesystem::path& _resolvedPath)
{
    const std::string key = ResourcePaths::NormalizeKey(_resolvedPath);
    if (std::shared_ptr<Texture> cached = FindCachedTexture(key))
    {
        return cached;
    }
    auto texture = std::make_shared<Texture>();
    if (FAILED(texture->Create(_resolvedPath.string().c_str())))
    {
        return nullptr;
    }
    g_textures[key] = texture;
    return texture;
}

std::shared_ptr<Texture> TextureCache::GetOrLoadEmbedded(
    const std::string& _cacheKey,
    const void* _blob,
    std::size_t _blobSize)
{
    if (_blob == nullptr || _blobSize == 0)
    {
        return nullptr;
    }
    if (std::shared_ptr<Texture> cached = FindCachedTexture(_cacheKey))
    {
        return cached;
    }
    auto texture = std::make_shared<Texture>();
    if (FAILED(texture->CreateFromMemory(_blob, _blobSize)))
    {
        return nullptr;
    }
    g_textures[_cacheKey] = texture;
    return texture;
}

void TextureCache::Clear()
{
    g_textures.clear();
}
