#pragma once

#include <cmath>
#include "03-Math/Vector.h"
#include "HKGameShared/Physics/PlayerBody.h"
#include "HKGameShared/Physics/StaticFieldCollision.h"

/**
 * @brief プレイヤーの通信状態に依存しない共通表示定義です。
 */
namespace PlayerPresentation
{
    /**
     * @brief 照準角度から弾の正規化進行方向を生成します。
     * @details Yaw・Pitchをラジアンへ変換して三角関数で方向を組み立て、単位ベクトルへ正規化します。
     * @param[in] _yawDegrees 水平方向の照準角度です。
     * @param[in] _pitchDegrees 上下方向の照準角度です。
     * @return 正規化済みの弾進行方向です。
     */
    inline Vector3 MakeAimDirection(float _yawDegrees, float _pitchDegrees)
    {
        constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
        const float yawRadians = _yawDegrees * DEGREES_TO_RADIANS;
        const float pitchRadians = _pitchDegrees * DEGREES_TO_RADIANS;
        const float horizontalLength = std::cos(pitchRadians);
        Vector3 direction{
            std::sin(yawRadians) * horizontalLength,
            std::sin(pitchRadians),
            std::cos(yawRadians) * horizontalLength};
        direction.Normalize();
        return direction;
    }

    inline const Vector3 SCALE{ 1.0f, 2.0f, 1.0f }; //!< Box表示へ適用する固定スケールです。
    inline constexpr float PLAYER_MODEL_SCALE = 0.01f; //!< センチメートル基準のAkaiをワールド単位へ合わせる倍率です。
    inline constexpr float PLAYER_MODEL_YAW_OFFSET_DEGREES = 180.0f; //!< Akaiの前方をエンジン前方へ合わせるヨー補正です。
    /**
     * @brief Capsule中心基準から足元を接地させるY補正を取得します。
     * @return 現在のCapsule寸法に応じた負のY補正です。
     */
    inline float GetModelGroundOffset()
    {
        return PlayerBody::GetGroundOffset();
    }

    /**
     * @brief 視点と発射原点のCapsule中心からの高さを取得します。
     * @return 現在のCapsule寸法に応じた高さです。
     */
    inline float GetViewAndFireHeightOffset(bool _isCrouching = false)
    {
        return PlayerBody::GetHalfHeight(_isCrouching) * (1.0f + PlayerBody::VIEW_HEIGHT_RATIO)
            - PlayerBody::GetHalfHeight();
    }

    // 視点と判定の原点を、同じ屈伸の進行度から補間します。
    inline float GetVisualViewOffset(float weight)
    {
        return std::lerp(GetViewAndFireHeightOffset(false), GetViewAndFireHeightOffset(true), weight);
    }

    // 名前表示と代替モデルのために、足元を固定した状態で見た目の半高を求めます。
    inline float GetVisualHalfHeight(float weight)
    {
        return std::lerp(PlayerBody::GetHalfHeight(), PlayerBody::GetHalfHeight(true), weight);
    }

    inline constexpr float FIRE_ORIGIN_FORWARD_OFFSET = 0.75f; //!< 鼻中心と発射原点を一致させる前方距離です。
}
