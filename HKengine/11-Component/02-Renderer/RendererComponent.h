#pragma once

#include <DirectXCollision.h>
#include <optional>

#include "11-Component/Component.h"


/**
 * @brief GameObjectを描画するComponentの基底クラスです。
 * @note 描画はRenderSystemがGameWorldを走査して呼び出します。
 */
class RendererComponent : public Component
{
public:
    /**
     * @brief RendererComponentを生成します。
     */
    RendererComponent() = default;

    /**
     * @brief RendererComponentを破棄します。
     */
    ~RendererComponent() override = default;

    /**
     * @brief このComponentを描画します。
     * @note 呼び出し前にRenderSystemがビュー行列と射影行列を設定済みです。
     */
    virtual void Draw() const = 0;

    /**
     * @brief シャドウマップ用の深度描画を行います。
     * @note 通常描画をそのまま使うComponentは既定実装で互換性を保ちます。
     */
    virtual void DrawShadowDepth() const;

    /** @brief カリング用のワールド境界を返します。未登録時と選択表示中は nullptr です。 */
    const DirectX::BoundingBox* GetStaticDrawBounds() const;
    /** @brief 単位立方体に収まる静的プリミティブの配置を確定し、描画境界を保存します。 */
    void CacheStaticUnitBounds();
    /** @brief 現在の描画全体を含む境界を返し、確定できない場合は通常通り描画します。 */
    virtual bool TryGetWorldDrawBounds(DirectX::BoundingBox& out) const
    {
        const auto* b = GetStaticDrawBounds();
        if (!b) return false;
        out = *b;
        return true;
    }

    /**
     * @brief 描画色を設定します。
     * @param[in] _red 赤成分です。
     * @param[in] _green 緑成分です。
     * @param[in] _blue 青成分です。
     * @param[in] _alpha 不透明度です。
     */
    void SetColor(float _red, float _green, float _blue, float _alpha = 1.0f);

    /**
     * @brief 描画色を取得します。
     * @return RGBAの描画色を返します。
     */
    DirectX::XMFLOAT4 GetColor() const;

    /**
     * @brief 選択中の縁取り表示を設定します。
     * @param[in] _isSelected 選択中として表示する場合はtrueです。
     */
    void SetSelected(bool _isSelected);

protected:
    /** @brief 通常の形状より大きな選択縁取りを描画するか返します。 */
    bool IsSelected() const { return m_isSelected; }

    /**
     * @brief 所有元GameObjectのTransformからワールド行列を作成します。
     * @param[out] _worldMatrix 作成したワールド行列です。転置はしていません。
     * @return 所有元が存在して作成できた場合はtrueを返します。
     */
    bool MakeWorldMatrix(DirectX::XMMATRIX& _worldMatrix) const;

    /**
     * @brief 描画前にGeometoryへワールド行列と色を設定します。
     * @return 設定できた場合はtrueを返します。
     * @note Geometoryのシェーダーは転置済み行列を要求するため、転置して渡します。
     */
    bool ApplyGeometoryState() const;

    /**
     * @brief 選択中のプリミティブを濃色で少し拡大して描く状態を設定します。
     * @return 縁取りを描画する場合はtrueを返します。
     */
    bool ApplySelectionOutlineState() const;

    /**
     * @brief 選択縁取り用に変更したカリング設定を通常描画へ戻します。
     */
    void RestoreSelectionOutlineState() const;

    /**
     * @brief 選択中のBoxを濃色の12辺で縁取り描画します。
     */
    void DrawSelectionBoxOutline() const;

private:
    DirectX::XMFLOAT4 m_color{ 1.0f, 1.0f, 1.0f, 1.0f }; //!< 描画色です。
    std::optional<DirectX::BoundingBox> m_staticDrawBounds;
    bool m_isSelected = false; //!< 選択中の縁取りを表示する場合はtrueです。
};
