#pragma once

#include <DirectXCollision.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>

#include "ModelSkinning.h"

namespace ModelDrawBounds
{
    /** @brief 頂点の読み込み時と姿勢評価時に使う、倍精度の境界集計です。 */
    struct Extents
    {
        double m_min[3]{};
        double m_max[3]{};
        bool m_hasPoints = false;
        bool m_isValid = true;

        /** @brief 点と数値誤差の上限を包含します。 @param[in] _point 座標です。 @param[in] _error 各軸の誤差上限です。 */
        void Include(const double* _point, const double* _error)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                const double low = _point[axis] - _error[axis];
                const double high = _point[axis] + _error[axis];
                if (!std::isfinite(low) || !std::isfinite(high)) m_isValid = false;
                m_min[axis] = m_hasPoints ? (std::min)(m_min[axis], low) : low;
                m_max[axis] = m_hasPoints ? (std::max)(m_max[axis], high) : high;
            }
            m_hasPoints = true;
        }

        /** @brief 読み込んだ頂点を包含します。 @param[in] _point GPUへ渡す位置です。 */
        void Include(const DirectX::XMFLOAT3& _point)
        {
            const double point[]{ _point.x, _point.y, _point.z };
            const double error[3]{};
            Include(point, error);
        }

        /** @brief 丸めで縮まない中心・半径形式へ変換します。 @param[out] _out 境界です。 @return 有限の境界があればtrueです。 */
        bool TryGetBox(DirectX::BoundingBox& _out) const
        {
            if (!m_isValid || !m_hasPoints) return false;
            float center[3]{};
            float radius[3]{};
            for (int axis = 0; axis < 3; ++axis)
            {
                center[axis] = static_cast<float>((m_min[axis] + m_max[axis]) * 0.5);
                radius[axis] = std::nextafter(static_cast<float>((std::max)(
                    static_cast<double>(center[axis]) - m_min[axis],
                    m_max[axis] - static_cast<double>(center[axis]))),
                    std::numeric_limits<float>::infinity());
                if (!std::isfinite(center[axis]) || !std::isfinite(radius[axis])) return false;
            }
            _out = DirectX::BoundingBox({ center[0], center[1], center[2] },
                { radius[0], radius[1], radius[2] });
            return true;
        }
    };

    /** @brief 有限かつ正の同次成分を持つアフィン行列か確認します。 @param[in] _matrix 描画行列です。 @return 計算可能ならtrueです。 */
    inline bool IsUsableMatrix(const DirectX::XMFLOAT4X4& _matrix)
    {
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column)
                if (!std::isfinite(_matrix.m[row][column])) return false;
        return _matrix._14 == 0.0f && _matrix._24 == 0.0f
            && _matrix._34 == 0.0f && _matrix._44 > 0.0f;
    }

    /** @brief シェーダーと同じ二段階変換で境界を包含します。 @param[in] _source 頂点範囲です。 @param[in] _pose スキン行列です。 @param[in] _world 描画行列です。 @param[in,out] _result 集計先です。 @return 安全に変換できればtrueです。 */
    inline bool IncludeTransformed(const Extents& _source, const DirectX::XMFLOAT4X4& _pose,
        const DirectX::XMFLOAT4X4& _world, Extents& _result)
    {
        if (!_source.m_isValid || !IsUsableMatrix(_pose) || !IsUsableMatrix(_world)) return false;
        if (!_source.m_hasPoints) return true;
        // 行列積2回、最大4影響の積和、同次除算を含む32演算分の丸め誤差上限です。
        // 固定のモデル余白は加えず、実際の項の絶対値から誤差を求めます。
        constexpr double unitRoundoff = std::numeric_limits<float>::epsilon() * 0.5;
        constexpr double gamma = (32.0 * unitRoundoff) / (1.0 - 32.0 * unitRoundoff);
        const double homogeneous = static_cast<double>(_pose._44) * _world._44;
        if (!std::isfinite(homogeneous) || homogeneous <= (std::numeric_limits<float>::min)()) return false;
        for (int corner = 0; corner < 8; ++corner)
        {
            double source[4]{ (corner & 1) ? _source.m_max[0] : _source.m_min[0],
                (corner & 2) ? _source.m_max[1] : _source.m_min[1],
                (corner & 4) ? _source.m_max[2] : _source.m_min[2], 1.0 };
            double posed[4]{};
            double poseMagnitude[4]{};
            for (int column = 0; column < 4; ++column)
                for (int row = 0; row < 4; ++row)
                {
                    const double term = source[row] * _pose.m[row][column];
                    posed[column] += term;
                    poseMagnitude[column] += std::abs(term);
                }
            for (double magnitude : poseMagnitude)
                if (magnitude > (std::numeric_limits<float>::max)() / 4.0) return false;
            double point[3]{};
            double error[3]{};
            for (int column = 0; column < 3; ++column)
            {
                double magnitude = 0.0;
                for (int row = 0; row < 4; ++row)
                {
                    point[column] += posed[row] * _world.m[row][column];
                    magnitude += poseMagnitude[row] * std::abs(_world.m[row][column]);
                }
                // 中間積のオーバーフローと非正規化数の誤差を扱えない場合は描画を維持します。
                if (magnitude > (std::numeric_limits<float>::max)() / 4.0) return false;
                point[column] /= homogeneous;
                error[column] = gamma / (1.0 - gamma)
                    * (magnitude / homogeneous + std::abs(point[column]))
                    + 32.0 * (std::numeric_limits<float>::min)() / homogeneous;
            }
            _result.Include(point, error);
        }
        return _result.m_isValid;
    }

    /** @brief 共有Modelに一度だけ構築する、GPU頂点に対応した境界です。 */
    struct Cache
    {
        Extents m_static;
        Extents m_unweighted;
        std::array<Extents, ModelSkinning::BONE_MAX> m_bones{};
        bool m_isSkinValid = true;
        int m_probeBone = -1; //!< 最初に正の重みが見つかったボーンです。

        /** @brief 正規化後のGPU頂点を登録します。 @param[in] _position 頂点位置です。 @param[in] _indices ボーン番号4個です。 @param[in] _weights 重み4個です。 */
        void IncludeVertex(const DirectX::XMFLOAT3& _position, const int* _indices, const float* _weights)
        {
            m_static.Include(_position);
            float totalWeight = 0.0f;
            for (int influence = 0; influence < 4; ++influence)
            {
                const int index = _indices[influence];
                if (index < 0 || index >= static_cast<int>(ModelSkinning::BONE_MAX)) continue;
                const float weight = _weights[influence];
                if (!std::isfinite(weight) || weight < 0.0f || weight > 1.0f) m_isSkinValid = false;
                totalWeight += weight;
                if (weight > 0.0f)
                {
                    m_bones[index].Include(_position);
                    if (m_probeBone < 0) m_probeBone = index;
                }
            }
            if (!std::isfinite(totalWeight)) m_isSkinValid = false;
            // 閾値付近の加算順序差も包含するため、無変形範囲にも含めます。
            constexpr float weightSumError = 4.0f * std::numeric_limits<float>::epsilon();
            if (totalWeight < 1e-4f * (1.0f + weightSumError)) m_unweighted.Include(_position);
        }

        /** @brief 境界の内側にある点を一定時間で求めます。 @param[in] _world 描画行列です。 @param[in] _palette 空なら静的描画です。 @param[out] _out 事前判定用の点です。 @return 安全に求められた場合はtrueです。 */
        template<class MatrixType>
        bool TryGetWorldProbe(const DirectX::XMMATRIX& _world,
            std::span<const MatrixType> _palette, DirectX::XMFLOAT3& _out) const
        {
            const Extents* source = &m_static;
            DirectX::XMFLOAT4X4 pose;
            DirectX::XMFLOAT4X4 world;
            DirectX::XMStoreFloat4x4(&pose, DirectX::XMMatrixIdentity());
            DirectX::XMStoreFloat4x4(&world, _world);
            if (!_palette.empty())
            {
                if (!m_isSkinValid || _palette.size() > m_bones.size()) return false;
                if (m_unweighted.m_hasPoints) source = &m_unweighted;
                else if (m_probeBone >= 0)
                {
                    source = &m_bones[m_probeBone];
                    if (static_cast<std::size_t>(m_probeBone) < _palette.size()) pose = _palette[m_probeBone];
                }
                else return false;
            }
            if (!source->m_hasPoints || !source->m_isValid || !m_static.m_isValid
                || !IsUsableMatrix(pose) || !IsUsableMatrix(world)) return false;
            // 凸なボーン別箱の中心は、同じアフィン変換後も本体の包含境界内にあります。
            DirectX::XMVECTOR point = DirectX::XMVectorSet(
                static_cast<float>((source->m_min[0] + source->m_max[0]) * 0.5),
                static_cast<float>((source->m_min[1] + source->m_max[1]) * 0.5),
                static_cast<float>((source->m_min[2] + source->m_max[2]) * 0.5), 1.0f);
            point = DirectX::XMVector4Transform(point, DirectX::XMLoadFloat4x4(&pose));
            point = DirectX::XMVector4Transform(point, _world);
            if (!(DirectX::XMVectorGetW(point) > 0.0f)) return false;
            DirectX::XMFLOAT3 result;
            DirectX::XMStoreFloat3(&result, DirectX::XMVectorDivide(point, DirectX::XMVectorSplatW(point)));
            if (!std::isfinite(result.x) || !std::isfinite(result.y) || !std::isfinite(result.z)) return false;
            _out = result;
            return true;
        }

        /** @brief 描画時のパレットから境界を計算します。 @param[in] _world 描画行列です。 @param[in] _palette 空なら静的描画です。 @param[out] _out ワールド境界です。 @return 包含を保証できる場合だけtrueです。 */
        template<class MatrixType>
        bool TryGetWorldBounds(const DirectX::XMMATRIX& _world,
            std::span<const MatrixType> _palette, DirectX::BoundingBox& _out) const
        {
            DirectX::XMFLOAT4X4 world;
            DirectX::XMFLOAT4X4 identity;
            DirectX::XMStoreFloat4x4(&world, _world);
            DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
            Extents result;
            if (_palette.empty())
            {
                if (!IncludeTransformed(m_static, identity, world, result)) return false;
            }
            else
            {
                if (!m_isSkinValid || !m_static.m_isValid || _palette.size() > m_bones.size()) return false;
                if (!IncludeTransformed(m_unweighted, identity, world, result)) return false;
                // 非負の重みと正の同次成分なら、混合後の描画位置は各影響位置の凸包内です。
                // 重みの和に丸め誤差があっても、最終的な同次除算後はこの包含関係を保ちます。
                for (std::size_t bone = 0; bone < m_bones.size(); ++bone)
                {
                    if (bone < _palette.size() && !IsUsableMatrix(_palette[bone])) return false;
                    if (!m_bones[bone].m_hasPoints) continue;
                    // GPUパレットの未使用スロットもBindBoneBufferと同じ単位行列です。
                    const DirectX::XMFLOAT4X4& pose = bone < _palette.size()
                        ? static_cast<const DirectX::XMFLOAT4X4&>(_palette[bone]) : identity;
                    if (!IncludeTransformed(m_bones[bone], pose, world, result)) return false;
                }
            }
            return result.TryGetBox(_out);
        }
    };
}
