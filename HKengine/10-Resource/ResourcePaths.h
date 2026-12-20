#pragma once

#include <filesystem>
#include <string>
#include <vector>

/** @brief モデルとテクスチャのパス解決に使う純粋関数を提供します。 */
namespace ResourcePaths
{
    /**
     * @brief キャッシュキー用にパスを正規化します。
     * @param[in] _path 正規化するパスです。
     * @return 区切りと大文字小文字を統一したキーです。
     */
    std::string NormalizeKey(const std::filesystem::path& _path);

    /**
     * @brief マテリアルのテクスチャを探索する候補を優先順で作成します。
     * @param[in] _modelFilePath モデルファイルのパスです。
     * @param[in] _textureNameFromMaterial assimpが取得したテクスチャ名です。
     * @return そのまま、モデル相対、ファイル名のみの順に並んだ候補です。
     */
    std::vector<std::filesystem::path> BuildTextureCandidates(
        const std::filesystem::path& _modelFilePath,
        const std::string& _textureNameFromMaterial);

    /**
     * @brief assimpの埋め込みテクスチャ参照を解析します。
     * @param[in] _textureNameFromMaterial assimpが取得したテクスチャ名です。
     * @param[out] _outIndex 解析できたaiScene::mTexturesの添字です。
     * @return 「*N」形式を正しく解析できた場合はtrueです。
     */
    bool TryParseEmbeddedTextureIndex(
        const std::string& _textureNameFromMaterial,
        unsigned int& _outIndex);
}
