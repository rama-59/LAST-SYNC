#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "HKClientRuntime/Presentation/UI/Layout/UiLayout.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

class Texture;

/** @brief UI画像の読み込みとGPU寿命を管理します。 */
class UiTextureCache final
{
public:
    /** @brief Textureの完全型が見える実装側で所有リソースを破棄します。 */
    ~UiTextureCache();
    /** @brief キャッシュと遅延破棄対象をすべて解放します。 */
    void Clear();
    /** @brief 前フレーム以前の遅延破棄テクスチャを解放します。 */
    void BeginFrame();
    /** @brief 指定画像を取得し、未読込なら読み込みます。失敗はReloadまで保持します。 */
    ImTextureRef GetOrLoad(const std::string& _path);
    /** @brief 指定画像の実ピクセルサイズを取得します。 */
    UiVector2 GetImageSize(const std::string& _path);
    /** @brief 指定画像を次回取得時に再読み込みさせます。 */
    void Reload(const std::string& _path);

private:
    /** @brief 読込失敗時に使用する2x2マゼンタ画像を生成します。 */
    Texture* GetPlaceholder();
    /** @brief TextureのSRVをImGuiテクスチャ参照へ変換します。 */
    static ImTextureRef ToTextureRef(const Texture& _texture);

    std::unordered_map<std::string, std::unique_ptr<Texture>> m_textures;
    std::vector<std::unique_ptr<Texture>> m_retiredTextures;
    std::unique_ptr<Texture> m_placeholder;
};

