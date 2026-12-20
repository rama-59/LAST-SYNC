#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>

class Texture;

/** @brief ファイルおよび埋め込みテクスチャを弱参照で共有します。 */
namespace TextureCache
{
    /**
     * @brief 解決済みファイルパスからテクスチャを取得します。
     * @param[in] _resolvedPath 読み込むテクスチャの解決済みパスです。
     * @return 読み込み済みTexture、失敗時はnullptrです。
     */
    std::shared_ptr<Texture> GetOrLoad(const std::filesystem::path& _resolvedPath);

    /**
     * @brief 圧縮された埋め込み画像からテクスチャを取得します。
     * @param[in] _cacheKey モデルと埋め込み添字を含む一意キーです。
     * @param[in] _blob PNGやJPGなどの圧縮バイト列です。
     * @param[in] _blobSize 圧縮バイト列のサイズです。
     * @return 読み込み済みTexture、失敗時はnullptrです。
     */
    std::shared_ptr<Texture> GetOrLoadEmbedded(
        const std::string& _cacheKey,
        const void* _blob,
        std::size_t _blobSize);

    /** @brief キャッシュが保持する弱参照をすべて破棄します。 */
    void Clear();
}
