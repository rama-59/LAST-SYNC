#pragma once

/**
 * @brief プレイヤーの当たり判定Capsuleの寸法です。
 * @note サーバーとクライアントで同じ値でなければ、クライアント予測と
 *       サーバー権威の結果がずれるため、必ず同じ設定ファイルから読み込みます。
 */
struct PlayerBodyDimensions
{
    float m_radius = 0.4f; //!< Capsuleの半径です。
    float m_halfHeight = 1.0f; //!< Capsule全体の半分の高さです。
};

/**
 * @brief 実行中に共有するプレイヤーCapsule寸法を管理します。
 */
namespace PlayerBody
{
    inline constexpr float MIN_RADIUS = 0.05f; //!< 設定できる半径の下限です。
    inline constexpr float MAX_RADIUS = 2.0f; //!< 設定できる半径の上限です。
    inline constexpr float MIN_HALF_HEIGHT = 0.1f; //!< 設定できる半分の高さの下限です。
    inline constexpr float MAX_HALF_HEIGHT = 5.0f; //!< 設定できる半分の高さの上限です。
    //! 視点と発射原点をCapsule中心から持ち上げる、半分の高さに対する比率です。
    inline constexpr float VIEW_HEIGHT_RATIO = 0.5f;

    /**
     * @brief 寸法が当たり判定に使用できるか確認します。
     * @param[in] _dimensions 検証する寸法です。
     * @return 使用できる場合はtrueを返します。
     */
    bool IsValid(const PlayerBodyDimensions& _dimensions);

    /**
     * @brief 現在共有されている寸法を取得します。
     * @return 現在の寸法です。
     */
    const PlayerBodyDimensions& Get();

    /**
     * @brief 共有する寸法を差し替えます。
     * @param[in] _dimensions 適用する寸法です。
     * @return 妥当で適用できた場合はtrueを返します。不正な場合は変更しません。
     */
    bool Set(const PlayerBodyDimensions& _dimensions);

    /**
     * @brief 共有する寸法を既定値へ戻します。
     */
    void Reset();

    /**
     * @brief Capsuleの半径を取得します。
     * @return 半径です。
     */
    float GetRadius();

    /**
     * @brief Capsule全体の半分の高さを取得します。
     * @return 半分の高さです。
     */
    float GetHalfHeight();

    /** @brief 姿勢に合わせた半高を、カプセルの半径以上に制限して返します。 */
    float GetHalfHeight(bool _isCrouching);

    // 立位を0、完全なしゃがみを1とする屈伸の補間率を求めます。
    float CrouchWeight(float step);
    // 屈伸途中のカプセルと被弾判定で共通の半高を返します。
    float HalfHeightAtStep(float step);

    /**
     * @brief Capsule全体の高さを取得します。
     * @return 全体の高さです。
     */
    float GetHeight();

    /**
     * @brief Capsule中心を基準に足元を接地させるY補正を取得します。
     * @return 負のY補正です。
     */
    float GetGroundOffset();

    /**
     * @brief Capsule中心から視点と発射原点までのY距離を取得します。
     * @return 中心からの高さです。
     */
    float GetViewHeightOffset();
}
