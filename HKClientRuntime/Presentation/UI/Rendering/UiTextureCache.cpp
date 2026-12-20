#include "UiTextureCache.h"

#include "08-Platform/DataPathResolver.h"
#include "13-Render/Core/Texture.h"

/** @brief 所有するUIテクスチャを破棄します。 */
UiTextureCache::~UiTextureCache() = default;

#include <array>
#include <cstdint>

/** @brief キャッシュと遅延破棄対象をすべて解放します。 */
void UiTextureCache::Clear()
{
    m_textures.clear();
    m_retiredTextures.clear();
    m_placeholder.reset();
}

/** @brief 前フレーム以前の遅延破棄テクスチャを解放します。 */
void UiTextureCache::BeginFrame()
{
    m_retiredTextures.clear();
}

/** @brief TextureのSRVをImGuiテクスチャ参照へ変換します。 */
ImTextureRef UiTextureCache::ToTextureRef(const Texture& _texture)
{
    return ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(_texture.GetResource())));
}

/** @brief 読込失敗時に使用する2x2マゼンタ画像を生成します。 */
Texture* UiTextureCache::GetPlaceholder()
{
    if (!m_placeholder)
    {
        constexpr std::array<std::uint32_t, 4> PIXELS{
            0xFFFF00FFU, 0xFF330033U, 0xFF330033U, 0xFFFF00FFU };
        m_placeholder = std::make_unique<Texture>();
        if (FAILED(m_placeholder->Create(DXGI_FORMAT_R8G8B8A8_UNORM, 2, 2, PIXELS.data())))
        {
            m_placeholder.reset();
        }
    }
    return m_placeholder.get();
}

/** @brief 指定画像を取得し、未読込なら読み込みます。 */
ImTextureRef UiTextureCache::GetOrLoad(const std::string& _path)
{
    const auto found = m_textures.find(_path);
    if (found != m_textures.end())
    {
        if (found->second)
        {
            return ToTextureRef(*found->second);
        }
        Texture* placeholder = GetPlaceholder();
        if (placeholder != nullptr)
        {
            return ToTextureRef(*placeholder);
        }
        return {};
    }

    auto texture = std::make_unique<Texture>();
    const std::string resolvedPath = DataPathResolver::Resolve(_path).string();
    bool isTextureCreated = false;
    if (!_path.empty())
    {
        isTextureCreated = SUCCEEDED(texture->Create(resolvedPath.c_str()));
    }
    if (!isTextureCreated)
    {
        // 失敗も記録し、明示的なReloadまでは同じファイルを読み直しません。
        m_textures.emplace(_path, nullptr);
        Texture* placeholder = GetPlaceholder();
        if (placeholder != nullptr)
        {
            return ToTextureRef(*placeholder);
        }
        return {};
    }
    Texture* result = texture.get();
    m_textures.emplace(_path, std::move(texture));
    return ToTextureRef(*result);
}

/** @brief 指定画像の実ピクセルサイズを取得します。 */
UiVector2 UiTextureCache::GetImageSize(const std::string& _path)
{
    (void)GetOrLoad(_path);
    const auto found = m_textures.find(_path);
    if (found != m_textures.end() && found->second)
    {
        return { static_cast<float>(found->second->GetWidth()), static_cast<float>(found->second->GetHeight()) };
    }
    Texture* placeholder = GetPlaceholder();
    if (placeholder != nullptr)
    {
        return { static_cast<float>(placeholder->GetWidth()), static_cast<float>(placeholder->GetHeight()) };
    }
    return {};
}

/** @brief 指定画像を次回取得時に再読み込みさせます。 */
void UiTextureCache::Reload(const std::string& _path)
{
    const auto found = m_textures.find(_path);
    if (found == m_textures.end())
    {
        return;
    }
    // 今フレームの描画命令が参照している可能性があるため、解放を次フレームまで遅らせます。
    if (found->second)
    {
        m_retiredTextures.push_back(std::move(found->second));
    }
    m_textures.erase(found);
}

