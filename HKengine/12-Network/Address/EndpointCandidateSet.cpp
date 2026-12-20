// 【接続候補の3つの一覧】
// m_candidates: 試行前も含む全候補。m_active: 今送信してよい候補。
// m_newlyActivated: 直近で有効になり、呼び出し側へまだ通知していない候補。
// 「有効」は疎通成功ではなく「試してよい」という意味です。成功経路はm_confirmedで別に記録します。
//
// 例: 候補[A, B, C]、間隔250msなら、作成時はAだけ有効です。
// Updateに250msを渡すとAとBが有効になり、さらに250msでCも加わります。
// BをConfirmした後は送信対象がBだけになり、Updateで候補を増やす処理も止まります。

#include "EndpointCandidateSet.h"

#include <algorithm>
#include <utility>

// 送信先候補の試行状態を初期化する関数
// 優先順を保って重複と上限超過を除き、先頭候補だけを直ちに有効化します。
EndpointCandidateSet::EndpointCandidateSet(std::vector<SocketEndpointKey> _orderedCandidates, NetworkProtocol::ConnectionDuration _attemptDelay)
    : m_attemptDelay(_attemptDelay)
{
    // 優先順位を保ちつつ、重複と上限超過を除いて候補数を制限します。
    for (const SocketEndpointKey& key : _orderedCandidates)
    {
        if (m_candidates.size() >= NetworkProtocol::MAX_ENDPOINT_CANDIDATES)
        {
            break;
        }
        if (std::find(m_candidates.begin(), m_candidates.end(), key) == m_candidates.end())
        {
            m_candidates.push_back(key);
        }
    }
    // 最初の候補は待ち時間なしで有効化し、残りはUpdateで段階的に追加します。
    if (!m_candidates.empty())
    {
        m_active.push_back(m_candidates.front());
        m_newlyActivated.push_back(m_candidates.front());
    }
}

// 未確定の間だけ、経過時間に応じて送信可能な候補を増やします。
// 経過時間を蓄積し、試行間隔を越えるたびに次候補を有効化します。経路確定後は進めません。
void EndpointCandidateSet::Update(NetworkProtocol::ConnectionDuration _elapsed)
{
    if (m_confirmed || _elapsed <= NetworkProtocol::ConnectionDuration::zero())
    {
        return;
    }
    m_elapsed += _elapsed;
    // 待ち時間ゼロはサーバー側の候補追加用で、未試行の経路をすべて即時有効にします。
    if (m_attemptDelay <= NetworkProtocol::ConnectionDuration::zero())
    {
        while (m_active.size() < m_candidates.size())
        {
            m_newlyActivated.push_back(m_candidates[m_active.size()]);
            m_active.push_back(m_candidates[m_active.size()]);
        }
        return;
    }
    // 余った時間を保持し、長いフレームで複数の試行間隔を越えた場合も追いつかせます。
    while (m_active.size() < m_candidates.size() && m_elapsed >= m_attemptDelay)
    {
        // m_activeは全候補の先頭から増えるため、現在の有効件数が次の候補の添字になります。
        // 例: 全候補[A,B,C]で有効件数2なら、添字2のCを有効にします。
        m_elapsed -= m_attemptDelay;
        m_active.push_back(m_candidates[m_active.size()]);
        m_newlyActivated.push_back(m_active.back());
    }
}

// 既存候補は成功扱いとし、新規候補だけ上限まで追加します。
// 重複と件数上限を確認して末尾へ追加し、待ち時間0かつ未確定なら直ちに有効化します。
bool EndpointCandidateSet::AddCandidate(const SocketEndpointKey& _key)
{
    // Handshakeの再送で同じ経路を再登録されても、候補数や試行順を変えないようにします。
    if (Contains(_key))
    {
        return true;
    }
    if (m_candidates.size() >= NetworkProtocol::MAX_ENDPOINT_CANDIDATES)
    {
        return false;
    }
    m_candidates.push_back(_key);
    if (m_attemptDelay <= NetworkProtocol::ConnectionDuration::zero() && !m_confirmed)
    {
        m_active.push_back(_key);
        m_newlyActivated.push_back(_key);
    }
    return true;
}

// 登録済みの候補数を取得する関数
// 有効化前の候補も含め、全候補一覧の件数を返します。
std::size_t EndpointCandidateSet::GetCandidateCount() const { return m_candidates.size(); }

// 現在送信可能な候補一覧を取得する関数
// 有効候補配列を参照するspanを返します。経路確定後の一覧は採用した1件です。
std::span<const SocketEndpointKey> EndpointCandidateSet::GetActiveCandidates() const { return m_active; }
// 新しく有効になった候補を取得する関数
// 新規有効候補の一覧を返すと同時に内部一覧を空にし、同じ通知の再取得を防ぎます。
std::vector<SocketEndpointKey> EndpointCandidateSet::TakeNewlyActivated() { return std::exchange(m_newlyActivated, {}); }
// 有効化済みの候補を一度だけ採用し、以降の送信先をその経路に絞ります。
// 指定候補が有効で未確定なら送信先をその1件へ絞り、未取得の有効化通知を消します。
bool EndpointCandidateSet::Confirm(const SocketEndpointKey& _key)
{
    if (m_confirmed || std::find(m_active.begin(), m_active.end(), _key) == m_active.end())
    {
        return false;
    }
    // assign(1, key)で送信対象を採用経路1件に置き換えます。
    // まだ消費されていない有効化通知も捨て、不要な経路への追加送信を止めます。
    m_confirmed = _key;
    m_active.assign(1, _key);
    m_newlyActivated.clear();
    return true;
}
// 採用済みの通信先候補を取得する関数
// 確定したキーをoptionalで返し、未確定なら空のoptionalを返します。
std::optional<SocketEndpointKey> EndpointCandidateSet::GetConfirmed() const { return m_confirmed; }
// 候補の登録有無を確認する関数
// 有効化前も含む全候補を検索し、一致するキーがあるかを返します。
bool EndpointCandidateSet::Contains(const SocketEndpointKey& _key) const { return std::find(m_candidates.begin(), m_candidates.end(), _key) != m_candidates.end(); }
