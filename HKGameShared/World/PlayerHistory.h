#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "01-Core/ClientId.h"
#include "03-Math/Vector.h"

/**
 * @brief サーバーが記録する1プレイヤー分の位置履歴サンプルです。
 */
struct PlayerHistorySample
{
    std::uint32_t m_tick = 0; //!< サンプルを記録したサーバーTickです。
    Vector3 m_position{}; //!< サンプル時点のプレイヤー位置です。
    float m_aimYawDegrees = 0.0f; //!< サンプル時点の水平照準角度です。
    std::uint32_t m_spawnEpoch = 0; //!< リスポーンごとに増加する世代番号です。
    bool m_isAlive = false; //!< サンプル時点で生存中ならtrueです。
    float m_crouchStep = 0.0f; //!< 記録時点の姿勢です。
};

/**
 * @brief クライアント別のプレイヤー位置履歴を管理します。
 * @note 履歴の所有者はSimulationであり、GameWorldや描画へ依存しません。
 */
class PlayerHistory final
{
public:
    static constexpr std::size_t CAPACITY = 64; //!< 1クライアントあたりの履歴Tick数です。

    /**
     * @brief 指定クライアントの履歴へサンプルを追加します。
     * @details IDと座標を検証し、同じTickは上書き、新しいTickはリングへ追加します。容量超過時は最古を置き換えます。
     * @param[in] _clientId 履歴を追加するクライアントIDです。
     * @param[in] _sample 追加する履歴サンプルです。
     */
    void Record(ClientId _clientId, const PlayerHistorySample& _sample);

    /**
     * @brief 指定Tickの履歴を補間して取得します。
     * @details 履歴範囲内は前後を補間し、範囲外は端の状態を返します。スポーン世代が異なる区間は補間しません。
     * @param[in] _clientId 取得対象のクライアントIDです。
     * @param[in] _tick 取得する小数サーバーTickです。
     * @param[out] _sample 補間またはクランプしたサンプルの出力先です。
     * @return 履歴が存在してサンプルを取得できた場合はtrueを返します。
     */
    bool SampleAt(
        ClientId _clientId,
        double _tick,
        PlayerHistorySample& _sample) const;

    /**
     * @brief 指定クライアントの履歴充填数を取得します。
     * @details ClientIdで履歴を検索し、存在しなければ0、あればリング内の有効件数を返します。
     * @param[in] _clientId 取得対象のクライアントIDです。
     * @return 記録済みサンプル数を返します。
     */
    std::size_t GetSampleCount(ClientId _clientId) const;

    /**
     * @brief 指定クライアントの履歴を削除します。
     * @details 指定ClientIdに対応するリングバッファを管理表から取り除きます。
     * @param[in] _clientId 削除対象のクライアントIDです。
     */
    void Forget(ClientId _clientId);

    /**
     * @brief すべてのクライアント履歴を削除します。
     * @details 履歴管理表を空にし、以前の試合や接続のサンプルを残さないようにします。
     */
    void Clear();

    /**
     * @brief 登録済みクライアントID一覧を取得します。
     * @details 空でない履歴のClientIdを集め、昇順に並べて返します。
     * @return 履歴を保持しているクライアントID一覧を返します。
     */
    std::vector<ClientId> GetClientIds() const;

private:
    struct RingBuffer
    {
        std::array<PlayerHistorySample, CAPACITY> m_samples{};
        std::size_t m_start = 0;
        std::size_t m_count = 0;
    };

    /**
     * @brief Tickの前後関係を符号付き差分で比較します。
     * @details 符号なし差分を符号付きへ変換して0以上か調べます。折り返し比較は差が半周未満であることが前提です。
     * @param[in] _left 比較する左側Tickです。
     * @param[in] _right 比較する右側Tickです。
     * @return leftがright以降ならtrueを返します。
     */
    static bool IsTickAtOrAfter(
        std::uint32_t _left,
        std::uint32_t _right);

    /**
     * @brief リングバッファの論理位置からサンプルを取得します。
     * @details 最古位置に論理添字を足して容量で剰余を取り、物理配列のサンプルを参照で返します。
     * @param[in] _buffer 参照するリングバッファです。
     * @param[in] _logicalIndex 最古サンプルからの論理インデックスです。
     * @return 指定位置のサンプルへの参照を返します。
     */
    static const PlayerHistorySample& GetSample(
        const RingBuffer& _buffer,
        std::size_t _logicalIndex);

    std::unordered_map<ClientId, RingBuffer> m_histories;
};
