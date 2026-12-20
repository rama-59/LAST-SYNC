#include "HudFeedback.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr float RADIANS_TO_DEGREES = 180.0f / 3.14159265358979323846f;
    constexpr float MIN_DIRECTION_LENGTH = 0.0001f;

    // 角度を-180～180度へ正規化する関数
    // 剰余を使って角度を-180度以上180度未満へ収めます。
    float WrapDegrees(float _degrees)
    {
        float wrapped = std::fmod(_degrees + 180.0f, 360.0f);
        if (wrapped < 0.0f)
        {
            wrapped += 360.0f;
        }
        return wrapped - 180.0f;
    }

    // 経過時間を差し引いて0で止める関数
    // 経過秒数を引き、下限0で止めます。
    float Decay(float _remainingSeconds, float _deltaSeconds)
    {
        return (std::max)(_remainingSeconds - _deltaSeconds, 0.0f);
    }
}

void HudFeedbackState::NotifyHitConfirmed(ClientId _victimClientId, std::uint16_t _damage)
{
    // 相手が変わったら、その相手に与えた分から集計し直す。
    if (damageTotal.victimClientId != _victimClientId)
    {
        damageTotal.victimClientId = _victimClientId;
        damageTotal.damage = 0;
    }
    damageTotal.damage += _damage;
    damageTotal.remainingSeconds = DAMAGE_TOTAL_SECONDS;

    // 撃破表示中は通常命中で上書きせず、撃破の手応えを優先します。
    if (m_isKillMarker && m_hitMarkerRemainingSeconds > 0.0f)
    {
        return;
    }
    m_isKillMarker = false;
    m_hitMarkerDurationSeconds = HIT_MARKER_SECONDS;
    m_hitMarkerRemainingSeconds = HIT_MARKER_SECONDS;
}

// サーバーが確定した撃破をHUDへ通知する関数
// 撃破用マーカーへ切り替え、撃破マーカーの表示時間を設定します。
void HudFeedbackState::NotifyKillConfirmed()
{
    m_isKillMarker = true;
    m_hitMarkerDurationSeconds = KILL_MARKER_SECONDS;
    m_hitMarkerRemainingSeconds = KILL_MARKER_SECONDS;
}

// 受信した被弾を方向表示へ反映する関数
// 同じ攻撃者の表示を更新し、新規なら方向と寿命を登録します。上限時は残り時間が最短の表示を除きます。
void HudFeedbackState::NotifyDamageTaken(ClientId _attackerClientId, float _angleDegrees)
{
    if (!std::isfinite(_angleDegrees))
    {
        return;
    }
    // 同じ相手からの連続被弾は方向と表示時間を更新し、攻撃者ごとの指示子を増やし過ぎないようにします。
    for (HudDamageIndicator& indicator : m_damageIndicators)
    {
        if (indicator.m_attackerClientId == _attackerClientId)
        {
            indicator.m_angleDegrees = _angleDegrees;
            indicator.m_remainingSeconds = DAMAGE_INDICATOR_SECONDS;
            return;
        }
    }
    if (m_damageIndicators.size() >= DAMAGE_INDICATOR_MAX)
    {
        // 上限では最も早く消える指示子を置き換えます。
        const auto oldest = std::min_element(
            m_damageIndicators.begin(), m_damageIndicators.end(),
            [](const HudDamageIndicator& _left, const HudDamageIndicator& _right)
            {
                return _left.m_remainingSeconds < _right.m_remainingSeconds;
            });
        m_damageIndicators.erase(oldest);
    }
    m_damageIndicators.push_back(HudDamageIndicator{
        _attackerClientId, _angleDegrees, DAMAGE_INDICATOR_SECONDS });
}

// 受信した撃破を履歴へ追加する関数
// 攻撃者・被害者・表示寿命を末尾へ追加し、件数上限を超えた古い履歴を先頭から除きます。
void HudFeedbackState::NotifyPlayerKilled(ClientId _killerClientId, ClientId _victimClientId)
{
    m_killFeed.push_back(HudKillFeedEntry{ _killerClientId, _victimClientId, KILL_FEED_SECONDS });
    while (m_killFeed.size() > KILL_FEED_MAX_ENTRIES)
    {
        m_killFeed.pop_front();
    }
}

// 受信通知によるHUD演出の寿命を更新する関数
// 有効な経過秒数でマーカー・被弾方向・撃破履歴を減衰させ、期限切れの表示を消します。
void HudFeedbackState::Update(float _deltaSeconds)
{
    if (!std::isfinite(_deltaSeconds) || _deltaSeconds <= 0.0f)
    {
        return;
    }
    // 命中表示の残り時間を進め、期限が切れたら撃破用の表示フラグも解除します。
    m_hitMarkerRemainingSeconds = Decay(m_hitMarkerRemainingSeconds, _deltaSeconds);
    if (m_hitMarkerRemainingSeconds <= 0.0f)
    {
        m_isKillMarker = false;
    }

    if (damageTotal.remainingSeconds > 0.0f)
    {
        damageTotal.remainingSeconds = Decay(damageTotal.remainingSeconds, _deltaSeconds);
        if (damageTotal.remainingSeconds <= 0.0f)
        {
            // 表示が消えた後の命中は、同じ相手でも新しい合計にする。
            damageTotal = {};
        }
    }

    // 各要素の寿命を減らしてから期限切れをまとめて除き、走査中の削除を避けます。
    for (HudDamageIndicator& indicator : m_damageIndicators)
    {
        indicator.m_remainingSeconds = Decay(indicator.m_remainingSeconds, _deltaSeconds);
    }
    std::erase_if(m_damageIndicators, [](const HudDamageIndicator& _indicator)
        {
            return _indicator.m_remainingSeconds <= 0.0f;
        });
    for (HudKillFeedEntry& entry : m_killFeed)
    {
        entry.m_remainingSeconds = Decay(entry.m_remainingSeconds, _deltaSeconds);
    }
    std::erase_if(m_killFeed, [](const HudKillFeedEntry& _entry)
        {
            return _entry.m_remainingSeconds <= 0.0f;
        });
}

// 接続切替などで戦闘通知の表示を消す関数
void HudFeedbackState::Clear()
{
    m_hitMarkerRemainingSeconds = 0.0f;
    m_isKillMarker = false;
    m_damageIndicators.clear();
    damageTotal = {};
    m_killFeed.clear();
}

// 命中マーカーの表示強度を取得する関数
// 通常命中か撃破かに応じた表示時間で残り時間を割り、0〜1の値を返します。
float HudFeedbackState::GetHitMarkerIntensity() const
{
    if (m_hitMarkerDurationSeconds <= 0.0f)
    {
        return 0.0f;
    }
    return std::clamp(m_hitMarkerRemainingSeconds / m_hitMarkerDurationSeconds, 0.0f, 1.0f);
}

// 現在の命中表示が撃破用か確認する関数
// 撃破通知で立て、表示終了時に下ろすフラグを返します。
bool HudFeedbackState::IsKillMarker() const
{
    return m_isKillMarker;
}

// 表示中の被弾方向一覧を取得する関数
// 攻撃者別の方向と残り表示時間を保持する配列を読み取り専用参照で返します。
const std::vector<HudDamageIndicator>& HudFeedbackState::GetDamageIndicators() const
{
    return m_damageIndicators;
}

const HudDamageTotal& HudFeedbackState::GetDamageTotal() const
{
    return damageTotal;
}

// 表示中の撃破履歴を取得する関数
// 攻撃者・被害者・残り表示時間を保持する待ち行列を読み取り専用参照で返します。
const std::deque<HudKillFeedEntry>& HudFeedbackState::GetKillFeed() const
{
    return m_killFeed;
}

// 攻撃者の位置から被弾方向を求める関数
// 被害者から攻撃者へのXZ方向をatan2で角度化し、視点Yawを差し引きます。同位置なら0を返します。
float ComputeDamageIndicatorAngle(
    const Vector3& _victimPosition,
    float _viewYawDegrees,
    const Vector3& _attackerPosition)
{
    const float deltaX = _attackerPosition.x - _victimPosition.x;
    const float deltaZ = _attackerPosition.z - _victimPosition.z;
    if (std::sqrt(deltaX * deltaX + deltaZ * deltaZ) < MIN_DIRECTION_LENGTH)
    {
        return 0.0f;
    }
    // 照準Yawと同じ規約(0度で+Z、90度で+X)で攻撃者の方位を求め、視線との差を画面角度にします。
    const float attackerYawDegrees = std::atan2(deltaX, deltaZ) * RADIANS_TO_DEGREES;
    return WrapDegrees(attackerYawDegrees - _viewYawDegrees);
}

// 受信通知の残り時間から透明度を求める関数
// 不正値や期限切れは0とし、フェード区間の残り時間の割合を0〜1に制限して返します。
float ComputeHudFadeAlpha(float _remainingSeconds, float _durationSeconds, float _fadeSeconds)
{
    if (!std::isfinite(_remainingSeconds) || _remainingSeconds <= 0.0f || _durationSeconds <= 0.0f)
    {
        return 0.0f;
    }
    const float clampedFade = std::clamp(_fadeSeconds, 0.0001f, _durationSeconds);
    return std::clamp(_remainingSeconds / clampedFade, 0.0f, 1.0f);
}

// 通知内のClientIdを表示名へ変換する関数
// 有効な自分のIDならYOU、表示名が届いていれば表示名、未着ならPにClientIdを付けた文字列を返します。
std::string FormatHudPlayerLabel(ClientId _clientId, ClientId _localClientId, std::string_view _displayName)
{
    if (IsValidClientId(_clientId) && _clientId == _localClientId)
    {
        return "YOU";
    }
    if (!_displayName.empty())
    {
        return std::string(_displayName);
    }
    return "P" + std::to_string(_clientId);
}
