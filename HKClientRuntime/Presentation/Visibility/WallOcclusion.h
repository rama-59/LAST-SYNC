#pragma once

#include "StaticBoxTree.h"

/** @brief 不透明な静的立方体だけを使い、描画範囲全体が隠れる場合だけ除外します。 */
class WallOcclusion final : private StaticBoxTree
{
public:
    struct View
    {
        DirectX::XMFLOAT3 eye, forward; // 描画に使うカメラ位置と単位前方ベクトルです。
        float nearPlane, farPlane;
    };
    /** @brief 実際の不透明な箱をわずかに内側へ縮め、端の数値誤差を安全側に扱います。 */
    void Build(std::vector<DirectX::BoundingOrientedBox> walls);
    using StaticBoxTree::Clear;
    /** @brief モデルの描画境界内の点の手前に壁がなければ、高価なボーン境界の計算を省きます。 */
    bool HasWallBefore(const View& view, const DirectX::XMFLOAT3& point) const;
    /** @brief 描画範囲の全体が隠れることを確認できた場合だけtrueを返します。 */
    bool Hides(const View& view, const DirectX::BoundingBox& bounds) const;

private:
    /** @brief 同一の凸な壁が全頂点を隠すことを検証し、複数の壁がある場合は範囲を分けて再検証します。 */
    bool Covers(const View& view, const DirectX::BoundingBox& whole, const DirectX::BoundingBox& part,
        unsigned splits) const;
};
