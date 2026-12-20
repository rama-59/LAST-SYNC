#include "PlayerHistory.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    /**
     * @brief 履歴補間用のVector3を線形補間します。
     * @details 2つの位置を指定割合で線形補間し、履歴時刻の中間位置を返します。
     * @param[in] _first 補間開始位置です。
     * @param[in] _second 補間終了位置です。
     * @param[in] _alpha 補間率です。
     * @return 補間後の位置を返します。
     */
    Vector3 LerpPosition(
        const Vector3& _first,
        const Vector3& _second,
        float _alpha)
    {
        return Vector3::Lerp(_first, _second, _alpha);
    }

    /**
     * @brief 2つの履歴サンプルを補間します。
     * @details 位置とYawを補間し、Tickは近い側、世代は先頭側、生存状態は両サンプルの論理積で決めます。
     * @param[in] _first 補間開始サンプルです。
     * @param[in] _second 補間終了サンプルです。
     * @param[in] _alpha 補間率です。
     * @return 補間後の履歴サンプルを返します。
     */
    PlayerHistorySample InterpolateSamples(
        const PlayerHistorySample& _first,
        const PlayerHistorySample& _second,
        float _alpha)
    {
        PlayerHistorySample result = _first;
        if (_alpha < 0.5f)
        {
            result.m_tick = _first.m_tick;
        }
        else
        {
            result.m_tick = _second.m_tick;
        }
        result.m_crouchStep = std::lerp(_first.m_crouchStep, _second.m_crouchStep, _alpha);
        result.m_position = LerpPosition(_first.m_position, _second.m_position, _alpha);
        result.m_aimYawDegrees = _first.m_aimYawDegrees
            + (_second.m_aimYawDegrees - _first.m_aimYawDegrees) * _alpha;
        result.m_spawnEpoch = _first.m_spawnEpoch;
        result.m_isAlive = _first.m_isAlive && _second.m_isAlive;
        return result;
    }
}

// プレイヤーの過去状態を履歴へ保存する関数
// IDと座標を検証し、同じTickは上書き、新しいTickはリングへ追加します。容量超過時は最古を置き換えます。
void PlayerHistory::Record(
    ClientId _clientId,
    const PlayerHistorySample& _sample)
{
    if (!IsValidClientId(_clientId)
        || !std::isfinite(_sample.m_position.x)
        || !std::isfinite(_sample.m_position.y)
        || !std::isfinite(_sample.m_position.z)
        || !std::isfinite(_sample.m_aimYawDegrees))
    {
        return;
    }

    // 相手ごとに固定容量の履歴を持ち、初回サンプルでリングの先頭と件数を初期化します。
    RingBuffer& buffer = m_histories[_clientId];
    if (buffer.m_count == 0)
    {
        buffer.m_samples[0] = _sample;
        buffer.m_start = 0;
        buffer.m_count = 1;
        return;
    }

    // 同じTickを再記録した場合は最新状態で上書きし、同じ時刻の履歴を二重に増やしません。
    PlayerHistorySample& newest = const_cast<PlayerHistorySample&>(
        GetSample(buffer, buffer.m_count - 1));
    if (newest.m_tick == _sample.m_tick)
    {
        newest = _sample;
        return;
    }

    // 古いTickは既存サンプルの修正だけを許可し、時系列の途中へ新しい要素を挿入しません。
    if (!IsTickAtOrAfter(_sample.m_tick, newest.m_tick))
    {
        for (std::size_t index = 0; index < buffer.m_count; ++index)
        {
            PlayerHistorySample& existing = const_cast<PlayerHistorySample&>(
                GetSample(buffer, index));
            if (existing.m_tick == _sample.m_tick)
            {
                existing = _sample;
                return;
            }
        }
        return;
    }

    // 末尾へ追加し、満杯なら最古位置を1つ進めて古い履歴から上書きします。
    const std::size_t writeIndex =
        (buffer.m_start + buffer.m_count) % CAPACITY;
    if (buffer.m_count == CAPACITY)
    {
        buffer.m_start = (buffer.m_start + 1) % CAPACITY;
    }
    else
    {
        ++buffer.m_count;
    }
    buffer.m_samples[writeIndex] = _sample;
}

// 指定した小数Tickのプレイヤー状態を復元する関数
// 履歴範囲内は前後を補間し、範囲外は端の状態を返します。スポーン世代が異なる区間は補間しません。
bool PlayerHistory::SampleAt(
    ClientId _clientId,
    double _tick,
    PlayerHistorySample& _sample) const
{
    const auto historyIt = m_histories.find(_clientId);
    if (historyIt == m_histories.end() || historyIt->second.m_count == 0
        || !std::isfinite(_tick))
    {
        return false;
    }

    // 保存範囲より前後の時刻では端の状態を使い、ここでは履歴外への移動予測を行いません。
    const RingBuffer& buffer = historyIt->second;
    const PlayerHistorySample& oldest = GetSample(buffer, 0);
    const PlayerHistorySample& newest = GetSample(buffer, buffer.m_count - 1);
    if (_tick <= static_cast<double>(oldest.m_tick))
    {
        _sample = oldest;
        return true;
    }
    if (_tick >= static_cast<double>(newest.m_tick))
    {
        _sample = newest;
        return true;
    }

    // 整数Tickで前後のサンプルを探し、小数部分を含む要求時刻から補間率を求めます。
    const double flooredTick = std::floor(_tick);
    std::uint32_t lowerTick = 0;
    if (flooredTick > 0.0f)
    {
        lowerTick = static_cast<std::uint32_t>(flooredTick);
    }
    for (std::size_t index = 0; index + 1 < buffer.m_count; ++index)
    {
        const PlayerHistorySample& first = GetSample(buffer, index);
        const PlayerHistorySample& second = GetSample(buffer, index + 1);
        if (first.m_tick > lowerTick || second.m_tick < lowerTick)
        {
            continue;
        }

        if (first.m_tick == second.m_tick)
        {
            _sample = first;
            return true;
        }

        const float alpha = static_cast<float>((std::clamp)(
            (_tick - static_cast<double>(first.m_tick))
                / static_cast<double>(second.m_tick - first.m_tick),
            0.0,
            1.0));
        // 復活前後など世代が異なる位置はつながず、要求時刻に近い側の状態を採用します。
        if (first.m_spawnEpoch != second.m_spawnEpoch)
        {
            if (alpha < 0.5f)
            {
                _sample = first;
            }
            else
            {
                _sample = second;
            }
            return true;
        }

        _sample = InterpolateSamples(first, second, alpha);
        return true;
    }

    _sample = newest;
    return true;
}

// 相手の保存済み履歴数を取得する関数
// ClientIdで履歴を検索し、存在しなければ0、あればリング内の有効件数を返します。
std::size_t PlayerHistory::GetSampleCount(ClientId _clientId) const
{
    const auto historyIt = m_histories.find(_clientId);
    if (historyIt == m_histories.end())
    {
        return 0;
    }
    return historyIt->second.m_count;
}

// 切断した相手などの履歴を削除する関数
// 指定ClientIdに対応するリングバッファを管理表から取り除きます。
void PlayerHistory::Forget(ClientId _clientId)
{
    m_histories.erase(_clientId);
}

// 全プレイヤーの位置履歴を初期化する関数
// 履歴管理表を空にし、以前の試合や接続のサンプルを残さないようにします。
void PlayerHistory::Clear()
{
    m_histories.clear();
}

// 履歴があるプレイヤーのID一覧を返す関数
// 空でない履歴のClientIdを集め、昇順に並べて返します。
std::vector<ClientId> PlayerHistory::GetClientIds() const
{
    std::vector<ClientId> clientIds;
    clientIds.reserve(m_histories.size());
    for (const auto& [clientId, buffer] : m_histories)
    {
        if (buffer.m_count != 0)
        {
            clientIds.push_back(clientId);
        }
    }
    std::sort(clientIds.begin(), clientIds.end());
    return clientIds;
}

// Tickが基準以降かを判定する関数
// 符号なし差分を符号付きへ変換して0以上か調べます。折り返し比較は差が半周未満であることが前提です。
bool PlayerHistory::IsTickAtOrAfter(
    std::uint32_t _left,
    std::uint32_t _right)
{
    return static_cast<std::int32_t>(_left - _right) >= 0;
}

// リングの論理位置から履歴を取得する関数
// 最古位置に論理添字を足して容量で剰余を取り、物理配列のサンプルを参照で返します。
const PlayerHistorySample& PlayerHistory::GetSample(
    const RingBuffer& _buffer,
    std::size_t _logicalIndex)
{
    return _buffer.m_samples[(_buffer.m_start + _logicalIndex) % CAPACITY];
}
