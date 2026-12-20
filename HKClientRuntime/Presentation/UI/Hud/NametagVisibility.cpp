#include "NametagVisibility.h"
#include <cmath>

/** @brief カメラから胴体中心までの有限線分を調べます。
 * @param[in] _camera カメラ位置です。 @param[in] _center 胴体中心です。 @return 遮蔽時はtrueです。 */
bool NametagOcclusion::IsOccluded(const DirectX::XMFLOAT3& _camera, const DirectX::XMFLOAT3& _center) const
{
    if (Empty()) return false;
    const auto origin = DirectX::XMLoadFloat3(&_camera);
    const auto delta = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&_center), origin);
    const float distance = DirectX::XMVectorGetX(DirectX::XMVector3Length(delta));
    if (!std::isfinite(distance) || distance <= 0.0f)
    {
        return true;
    }
    return AnyHit(origin, DirectX::XMVectorScale(delta, 1.0f / distance), distance,
        [](const auto&, float) { return true; });
}

/** @brief DirectXのクリップ領域内の点だけを画面座標へ変換します。
 * @param[in] _point ワールド座標です。 @param[in] _viewProjection 描画行列です。
 * @param[out] _screen 正規化画面座標です。 @return 画面内ならtrueです。 */
bool ProjectNametagPoint(const DirectX::XMFLOAT3& _point,
    const DirectX::XMFLOAT4X4& _viewProjection, DirectX::XMFLOAT2& _screen)
{
    DirectX::XMFLOAT4 clip;
    DirectX::XMStoreFloat4(&clip, DirectX::XMVector4Transform(
        DirectX::XMVectorSet(_point.x, _point.y, _point.z, 1.0f), DirectX::XMLoadFloat4x4(&_viewProjection)));
    if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w)
        || clip.w <= 0.0f || clip.x < -clip.w || clip.x > clip.w || clip.y < -clip.w || clip.y > clip.w
        || clip.z < 0.0f || clip.z > clip.w)
    {
        return false;
    }
    _screen = { (clip.x / clip.w + 1.0f) * 0.5f, (1.0f - clip.y / clip.w) * 0.5f };
    return true;
}
