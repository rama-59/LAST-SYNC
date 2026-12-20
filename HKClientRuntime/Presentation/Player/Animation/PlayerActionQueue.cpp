#include "PlayerActionQueue.h"

#include <algorithm>
#include <cmath>

/**
 * @brief 2つのアクションを発生Tickと被弾優先順位で比較する関数です。
 * @details ServerTick順に比較し、同時刻なら被弾を優先、同じ種類ならClientId順に並べます。
 * @param[in] _left 比較する左側のイベントです。
 * @param[in] _right 比較する右側のイベントです。
 * @return leftを先に処理する場合はtrueです。
 */
bool PlayerActionQueue::IsBefore(
    const PlayerActionEvent& _left,
    const PlayerActionEvent& _right)
{
    if (_left.m_serverTick != _right.m_serverTick)
    {
        return _left.m_serverTick < _right.m_serverTick;
    }

    // 同じTickに発砲と被弾が届いた場合は、被弾を先に処理します。
    if (_left.m_type != _right.m_type)
    {
        return _left.m_type == PLAYER_ACTION_TYPE::HIT;
    }

    return _left.m_playerClientId < _right.m_playerClientId;
}

/**
 * @brief 単発アクションを発生Tick順の待ち行列へ追加する関数です。
 * @details Tick・種類・ClientIdの順序で挿入位置を探し、待ち行列の並びを保って挿入します。
 * @param[in] _event 追加する単発アクションです。
 */
void PlayerActionQueue::Enqueue(const PlayerActionEvent& _event)
{
    const auto insertIt = std::upper_bound(
        m_events.begin(),
        m_events.end(),
        _event,
        [](const PlayerActionEvent& _value, const PlayerActionEvent& _current)
        {
            return IsBefore(_value, _current);
        });
    m_events.insert(insertIt, _event);
}

/**
 * @brief 表示Tickへ到達した先頭イベントを取り出す関数です。
 * @details 不正な時刻を拒否し、期限切れを捨てながら先頭を確認して、再生可能な1件だけ取り出します。
 * @param[in] _renderTick 現在の表示Tickです。
 * @param[out] _event 取り出したイベントです。
 * @return 再生可能なイベントを取り出した場合はtrueです。
 */
bool PlayerActionQueue::TryPopReady(
    double _renderTick,
    PlayerActionEvent& _event)
{
    if (!std::isfinite(_renderTick))
    {
        return false;
    }

    while (!m_events.empty())
    {
        const PlayerActionEvent& queuedEvent = m_events.front();
        const double eventAge = _renderTick
            - static_cast<double>(queuedEvent.m_serverTick);
        // 表示時刻に対して古すぎる通知は捨て、遅れて届いた過去の動作を今の姿勢へ重ねないようにします。
        if (eventAge > static_cast<double>(MAX_EVENT_AGE_TICKS))
        {
            m_events.pop_front();
            continue;
        }

        // 先頭が未来なら後続もまだ再生できないため、キューに残して次の描画更新を待ちます。
        if (static_cast<double>(queuedEvent.m_serverTick) > _renderTick)
        {
            return false;
        }

        _event = queuedEvent;
        m_events.pop_front();
        return true;
    }

    return false;
}

/**
 * @brief 保持中の単発アクションをすべて破棄する関数です。
 * @details 待ち行列を空にし、切断や状態切替後に古い演出が再生されるのを防ぎます。
 */
void PlayerActionQueue::Clear()
{
    m_events.clear();
}

/**
 * @brief 待ち行列に保持しているイベント数を取得する関数です。
 * @details 再生待ち行列に残っている要素数を返します。
 * @return 保持中のイベント数です。
 */
std::size_t PlayerActionQueue::GetSize() const
{
    return m_events.size();
}
