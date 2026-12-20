#pragma once

#include <cstdint>
#include <span>

#include "01-Core/ClientId.h"
#include "03-Math/Vector.h"

class ByteWriter;

/**
 * @brief サーバーでダメージが適用されたことを通知する情報です。
 */
struct DamageAppliedMessage
{
    std::uint32_t m_serverTick = 0; //!< ダメージが適用されたサーバーTickです。
    ClientId m_attackerClientId = INVALID_CLIENT_ID; //!< 攻撃者のClientIdです。
    ClientId m_victimClientId = INVALID_CLIENT_ID; //!< 被害者のClientIdです。
    Vector3 m_hitPosition{}; //!< ダメージが適用されたワールド位置です。
    std::uint16_t m_damage = 0; //!< 適用されたダメージ量です。
};

/**
 * @brief 撃破の原因です。
 */
enum class PLAYER_KILL_REASON : std::uint8_t
{
    WEAPON = 0, //!< 他プレイヤーの攻撃です。
    SELF_OR_WORLD = 1, //!< 自滅または環境による死亡です。撃破者はいません。
};

/**
 * @brief サーバーで撃破が確定したことを通知する情報です。
 * @note キルログはこの値を並べるだけで、クライアントは撃破者を推測しません。
 */
struct PlayerKilledMessage
{
    std::uint32_t m_serverTick = 0; //!< 撃破が確定したサーバーTickです。
    ClientId m_killerClientId = INVALID_CLIENT_ID; //!< 撃破者です。自滅・環境死ではINVALID_CLIENT_IDです。
    ClientId m_victimClientId = INVALID_CLIENT_ID; //!< 倒されたプレイヤーです。
    PLAYER_KILL_REASON m_reason = PLAYER_KILL_REASON::WEAPON; //!< 撃破の原因です。
};

/**
 * @brief 戦闘イベント通知の通信変換を行う名前空間です。
 */
namespace CombatEventSerializer
{
    constexpr std::uint32_t DAMAGE_APPLIED_PAYLOAD_SIZE = 26;
    constexpr std::uint32_t PLAYER_KILLED_PAYLOAD_SIZE = 13;

    /**
     * @brief 撃破通知をバイト列へ書き込みます。
     * @details IDと原因の整合性を検証し、Tick・撃破者・被害者・原因を一時バッファから追加します。
     * @param[in,out] _writer 書き込み先のByteWriterです。
     * @param[in] _message 書き込む撃破情報です。
     * @return 書き込みに成功した場合はtrueです。
     */
    bool Write(ByteWriter& _writer, const PlayerKilledMessage& _message);

    /**
     * @brief バイト列から撃破通知を読み取ります。
     * @details 固定長と原因の範囲を確認し、IDとの整合性まで検証してから出力を更新します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _message 復元した撃破情報です。
     * @return 読み取りと検証に成功した場合はtrueです。
     */
    bool Read(std::span<const std::uint8_t> _payload, PlayerKilledMessage& _message);

    /**
     * @brief ダメージ適用通知をバイト列へ書き込みます。
     * @details 通知内容を検証し、Tick・攻撃者・被害者・命中位置・ダメージ量を一時バッファから追加します。
     * @param[in,out] _writer 書き込み先のByteWriterです。
     * @param[in] _message 書き込むダメージ適用情報です。
     * @return 書き込みに成功した場合はtrueです。
     */
    bool Write(ByteWriter& _writer, const DamageAppliedMessage& _message);

    /**
     * @brief バイト列からダメージ適用通知を読み取ります。
     * @details 固定長の本文から各項目を復元し、ID・命中位置・ダメージ量の検証成功時に出力を更新します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _message 復元したダメージ適用情報です。
     * @return 読み取りと検証に成功した場合はtrueです。
     */
    bool Read(
        std::span<const std::uint8_t> _payload,
        DamageAppliedMessage& _message);
}
