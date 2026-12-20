#pragma once

#include <cstdint>
#include <span>

#include "01-Core/ClientId.h"
#include "01-Core/ObjectId.h"
#include "03-Math/Vector.h"

class ByteWriter;

/**
 * @brief サーバーが全クライアントへ通知する実弾生成情報です。
 */
struct ProjectileSpawnMessage
{
    ObjectId m_projectileObjectId = INVALID_OBJECT_ID; //!< サーバー上の実弾ObjectIdです。
    ClientId m_shooterClientId = INVALID_CLIENT_ID; //!< 発射したクライアントIDです。
    std::uint32_t m_spawnTick = 0; //!< 弾を発射したサーバーTickです。
    Vector3 m_position{}; //!< 弾の生成位置です。
    Vector3 m_direction{}; //!< 正規化済みの進行方向です。
    float m_speed = 0.0f; //!< 1秒あたりの移動距離です。
    float m_lifetimeSeconds = 0.0f; //!< 表示を継続する秒数です。
};

/**
 * @brief 実弾が何に当たったかの種別です。
 * @note 着弾音の出し分けだけに使います。誰に当たったかはDamageAppliedが運びます。
 */
enum class PROJECTILE_IMPACT_KIND : std::uint8_t
{
    WORLD = 0, //!< マップなどの静的物です。
    PLAYER = 1, //!< プレイヤーです。
};

/**
 * @brief サーバーが全クライアントへ通知する実弾命中情報です。
 */
struct ProjectileImpactMessage
{
    ObjectId m_projectileObjectId = INVALID_OBJECT_ID; //!< 命中したサーバー実弾ObjectIdです。
    Vector3 m_hitPosition{}; //!< サーバーで確定した命中位置です。
    PROJECTILE_IMPACT_KIND m_kind = PROJECTILE_IMPACT_KIND::WORLD; //!< 命中した対象の種別です。
};

/**
 * @brief 実弾生成通知の通信変換を行う名前空間です。
 */
namespace ProjectileSerializer
{
    constexpr std::uint32_t SPAWN_PAYLOAD_SIZE = 44;
    constexpr std::uint32_t IMPACT_PAYLOAD_SIZE = 17;

    /**
     * @brief 実弾生成通知をバイト列へ書き込みます。
     * @details 生成情報を検証し、ID・Tick・位置・方向・速度・寿命を一時バッファから追加します。
     * @param[in,out] _writer 書き込み先です。
     * @param[in] _message 書き込む実弾情報です。
     * @return 書き込みに成功した場合はtrueです。
     */
    bool Write(ByteWriter& _writer, const ProjectileSpawnMessage& _message);

    /**
     * @brief バイト列から実弾生成通知を読み取ります。
     * @details 固定長の本文から生成情報を復元し、IDや方向・速度・寿命の検証成功時に出力を更新します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _message 復元した実弾情報です。
     * @return 読み取りと検証に成功した場合はtrueです。
     */
    bool Read(
        std::span<const std::uint8_t> _payload,
        ProjectileSpawnMessage& _message);

    /**
     * @brief 実弾命中通知をバイト列へ書き込みます。
     * @details 弾ID・命中位置・対象種別を検証し、その順序で出力先へ書き込みます。
     * @param[in,out] _writer 書き込み先です。
     * @param[in] _message 書き込む命中情報です。
     * @return 書き込みに成功した場合はtrueです。
     */
    bool Write(ByteWriter& _writer, const ProjectileImpactMessage& _message);

    /**
     * @brief バイト列から実弾命中通知を読み取ります。
     * @details 固定長と弾ID・命中位置・対象種別を検証し、成功時だけ復元結果を出力します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _message 復元した命中情報です。
     * @return 読み取りと検証に成功した場合はtrueです。
     */
    bool Read(
        std::span<const std::uint8_t> _payload,
        ProjectileImpactMessage& _message);
}

// 飛翔時間を持たない射撃。始点と終点を同時に送り、通知の順序逆転を避ける。
enum class SHOT_HIT_KIND : std::uint8_t { MISS = 0, WORLD = 1, PLAYER = 2 };
struct ShotTraceMessage
{
    ObjectId m_shotId = INVALID_OBJECT_ID;
    ClientId m_shooterClientId = INVALID_CLIENT_ID;
    std::uint32_t m_fireTick = 0;
    Vector3 m_origin{};
    Vector3 m_endpoint{};
    SHOT_HIT_KIND m_kind = SHOT_HIT_KIND::MISS;
};
namespace ShotTraceSerializer
{
    constexpr std::uint32_t PAYLOAD_SIZE = 37;
    bool Write(ByteWriter& _writer, const ShotTraceMessage& _message);
    bool Read(std::span<const std::uint8_t> _payload, ShotTraceMessage& _message);
}
