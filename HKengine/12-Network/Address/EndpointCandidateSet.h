#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "SocketEndpointKey.h"
#include "12-Network/NetworkProtocol.h"

/** @brief Happy Eyeballsの有効候補と確定候補を時間注入で管理します。 */
class EndpointCandidateSet
{
public:
    /**
     * @brief 候補を指定順で作成します。
     * @details 優先順を保って重複と上限超過を除き、先頭候補だけを直ちに有効化します。
     * @param[in] _orderedCandidates 候補順です。
     * @param[in] _attemptDelay 追加間隔です。
     */
    EndpointCandidateSet(std::vector<SocketEndpointKey> _orderedCandidates, NetworkProtocol::ConnectionDuration _attemptDelay);
    /**
     * @brief 経過時間で次候補を有効化します。
     * @details 経過時間を蓄積し、試行間隔を越えるたびに次候補を有効化します。経路確定後は進めません。
     * @param[in] _elapsed 経過時間です。
     */
    void Update(NetworkProtocol::ConnectionDuration _elapsed);
    /**
     * @brief 候補を追加します。
     * @details 重複と件数上限を確認して末尾へ追加し、待ち時間0かつ未確定なら直ちに有効化します。
     * @param[in] _key 追加キーです。
     * @return 追加済みまたは追加できた場合true、上限超過時falseです。
     */
    bool AddCandidate(const SocketEndpointKey& _key);
    /**
     * @brief 保持している候補数を取得します。
     * @details 有効化前の候補も含め、全候補一覧の件数を返します。
     * @return 候補数です。
     */
    std::size_t GetCandidateCount() const;
    /**
     * @brief 有効候補を取得します。
     * @details 有効候補配列を参照するspanを返します。経路確定後の一覧は採用した1件です。
     * @return 有効候補の参照です。
     */
    std::span<const SocketEndpointKey> GetActiveCandidates() const;
    /**
     * @brief 今回有効化された候補を取得し消費します。
     * @details 新規有効候補の一覧を返すと同時に内部一覧を空にし、同じ通知の再取得を防ぎます。
     * @return 新規候補です。
     */
    std::vector<SocketEndpointKey> TakeNewlyActivated();
    /**
     * @brief 有効候補を確定します。
     * @details 指定候補が有効で未確定なら送信先をその1件へ絞り、未取得の有効化通知を消します。
     * @param[in] _key 確定キーです。
     * @return 成功時trueです。
     */
    bool Confirm(const SocketEndpointKey& _key);
    /**
     * @brief 確定済み候補を取得します。
     * @details 確定したキーをoptionalで返し、未確定なら空のoptionalを返します。
     * @return 確定候補です。
     */
    std::optional<SocketEndpointKey> GetConfirmed() const;
    /**
     * @brief 候補集合にキーがあるか判定します。
     * @details 有効化前も含む全候補を検索し、一致するキーがあるかを返します。
     * @param[in] _key 判定キーです。
     * @return 含む場合trueです。
     */
    bool Contains(const SocketEndpointKey& _key) const;
private:
    std::vector<SocketEndpointKey> m_candidates;
    std::vector<SocketEndpointKey> m_active;
    std::vector<SocketEndpointKey> m_newlyActivated;
    NetworkProtocol::ConnectionDuration m_attemptDelay{};
    NetworkProtocol::ConnectionDuration m_elapsed{};
    std::optional<SocketEndpointKey> m_confirmed;
};
