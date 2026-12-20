#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>

#include "01-Core/ClientId.h"

/**
 * @brief プレイヤーへ再生する単発アクションの種類です。
 */
enum class PLAYER_ACTION_TYPE : std::uint8_t
{
    FIRE = 0,
    HIT = 1,
};

/**
 * @brief 表示Tickと対象プレイヤーを持つ単発アクションです。
 */
struct PlayerActionEvent
{
    ClientId m_playerClientId = INVALID_CLIENT_ID; //!< アクション対象のClientIdです。
    std::uint32_t m_serverTick = 0; //!< アクションが発生したサーバーTickです。
    PLAYER_ACTION_TYPE m_type = PLAYER_ACTION_TYPE::FIRE; //!< 再生するアクション種別です。
};

/**
 * @brief 受信した単発アクションを表示Tickまで保持する待ち行列です。
 */
class PlayerActionQueue
{
public:
    static constexpr std::uint32_t MAX_EVENT_AGE_TICKS = 60; //!< 破棄するイベントの最大経過Tickです。

    /**
     * @brief 単発アクションを発生Tick順の待ち行列へ追加します。
     * @details Tick・種類・ClientIdの順序で挿入位置を探し、待ち行列の並びを保って挿入します。
     * @param[in] _event 追加する単発アクションです。
     */
    void Enqueue(const PlayerActionEvent& _event);

    /**
     * @brief 表示Tickへ到達した先頭イベントを取り出します。
     * @details 不正な時刻を拒否し、期限切れを捨てながら先頭を確認して、再生可能な1件だけ取り出します。
     * @param[in] _renderTick 現在の表示Tickです。
     * @param[out] _event 取り出したイベントです。
     * @return 再生可能なイベントを取り出した場合はtrueです。
     * @note 表示Tickを既に過ぎたイベントも、期限内なら即座に返します。
     */
    bool TryPopReady(double _renderTick, PlayerActionEvent& _event);

    /**
     * @brief 保持中の単発アクションをすべて破棄します。
     * @details 待ち行列を空にし、切断や状態切替後に古い演出が再生されるのを防ぎます。
     */
    void Clear();

    /**
     * @brief 待ち行列に保持しているイベント数を取得します。
     * @details 再生待ち行列に残っている要素数を返します。
     * @return 保持中のイベント数です。
     */
    std::size_t GetSize() const;

private:
    /**
     * @brief 2つのアクションを表示順に比較します。
     * @details ServerTick順に比較し、同時刻なら被弾を優先、同じ種類ならClientId順に並べます。
     * @param[in] _left 比較する左側のイベントです。
     * @param[in] _right 比較する右側のイベントです。
     * @return leftを先に処理する場合はtrueです。
     */
    static bool IsBefore(
        const PlayerActionEvent& _left,
        const PlayerActionEvent& _right);

private:
    std::deque<PlayerActionEvent> m_events;
};
