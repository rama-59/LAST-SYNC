#pragma once

#include <memory>

class PixelShader;

/**
 * @brief シーン合成時に選択できるポストプロセス効果です。
 */
enum class POST_PROCESS_EFFECT
{
    COPY,
    GRAYSCALE,
    VIGNETTE,
};

/**
 * @brief 画面合成用ピクセルシェーダーと現在の効果を管理します。
 */
class PostProcess final
{
public:
    /**
     * @brief 画面合成用シェーダーを初期化します。
     * @return 初期化に成功した場合はtrueを返します。
     */
    bool Initialize();

    /**
     * @brief 画面合成用シェーダーを破棄します。
     */
    void Shutdown();

    /**
     * @brief 現在のポストプロセス効果を設定します。
     * @param[in] _effect 設定する効果です。
     */
    void SetEffect(POST_PROCESS_EFFECT _effect);

    /**
     * @brief 現在のポストプロセス効果を取得します。
     * @return 現在の効果です。
     */
    POST_PROCESS_EFFECT GetEffect() const;

    /**
     * @brief 現在の効果に対応するピクセルシェーダーを取得します。
     * @return 合成用ピクセルシェーダーです。未初期化時はnullptrです。
     */
    PixelShader* GetPixelShader() const;

private:
    std::shared_ptr<PixelShader> m_copyShader;
    std::shared_ptr<PixelShader> m_grayscaleShader;
    std::shared_ptr<PixelShader> m_vignetteShader;
    POST_PROCESS_EFFECT m_effect = POST_PROCESS_EFFECT::COPY;
};
