#pragma once

#include "../../Visibility/StaticBoxTree.h"

/** @brief 描画される静的マップ形状を保持するネームタグ専用の遮蔽キャッシュです。
 * @note 箱は正確なOBB、曲面とモデルは外接OBBです。移動・射撃の衝突設定は変更しません。 */
class NametagOcclusion final : private StaticBoxTree
{
public:
    using StaticBoxTree::Build;
    using StaticBoxTree::Clear;
    /** @brief 有限線分と静的マップの交差を判定します。
     * @param[in] _camera 描画カメラ位置です。 @param[in] _center 補間済み胴体中心です。
     * @return 中心までに遮蔽物がある場合はtrueです。中心より後ろの壁は含みません。 */
    bool IsOccluded(const DirectX::XMFLOAT3& _camera, const DirectX::XMFLOAT3& _center) const;

};

/** @brief ワールド座標の点が描画カメラの画面内にあるか判定して正規化画面座標へ変換します。
 * @param[in] _point 判定点です。 @param[in] _viewProjection 転置していない描画行列です。
 * @param[out] _screen 左上0、右下1の座標です。 @return 全クリップ面の内側ならtrueです。 */
bool ProjectNametagPoint(const DirectX::XMFLOAT3& _point,
    const DirectX::XMFLOAT4X4& _viewProjection, DirectX::XMFLOAT2& _screen);

/** @brief 胴体中心の画面内判定に通った場合だけ有限線分の遮蔽判定を実行します。
 * @param[in] _center 補間済み胴体中心です。 @param[in] _viewProjection 描画行列です。
 * @param[in] _isOccluded 中心までの遮蔽を返す関数です。 @return このフレームに表示できればtrueです。 */
template<class OcclusionQuery>
bool IsNametagVisible(const DirectX::XMFLOAT3& _center,
    const DirectX::XMFLOAT4X4& _viewProjection, OcclusionQuery&& _isOccluded)
{
    DirectX::XMFLOAT2 screen;
    return ProjectNametagPoint(_center, _viewProjection, screen) && !_isOccluded();
}
