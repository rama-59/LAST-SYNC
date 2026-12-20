#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

#include "01-Core/ClientId.h"
#include "03-Math/Vector.h"

/**
 * @brief 被弾方向の指示子1つ分の状態です。
 */
struct HudDamageIndicator
{
    ClientId m_attackerClientId = INVALID_CLIENT_ID; //!< 攻撃者です。同じ攻撃者の指示子は更新して重ねません。
    float m_angleDegrees = 0.0f; //!< 画面上の角度です。0で画面上(前方)、90で右、180で下(後方)です。
    float m_remainingSeconds = 0.0f; //!< 表示の残り時間です。
};

// 現在表示している、同じ相手に続けて与えたダメージの合計。
struct HudDamageTotal
{
    ClientId victimClientId = INVALID_CLIENT_ID;
    std::uint32_t damage = 0;
    float remainingSeconds = 0.0f;
};

/**
 * @brief キルログ1行分の状態です。
 */
struct HudKillFeedEntry
{
    ClientId m_killerClientId = INVALID_CLIENT_ID; //!< 撃破者です。自滅・環境死ではINVALID_CLIENT_IDです。
    ClientId m_victimClientId = INVALID_CLIENT_ID; //!< 倒されたプレイヤーです。
    float m_remainingSeconds = 0.0f; //!< 表示の残り時間です。
};

/**
 * @brief ヒットマーカー・ダメージ合計・被弾方向・キルログの表示状態です。
 * @note 描画から分離し、GPUに依存しない単体テストの対象にします。
 */
class HudFeedbackState final
{
public:
    static constexpr float HIT_MARKER_SECONDS = 0.15f; //!< 通常命中の表示時間です。
    static constexpr float KILL_MARKER_SECONDS = 0.4f; //!< 撃破時の表示時間です。
    static constexpr float DAMAGE_INDICATOR_SECONDS = 1.2f; //!< 被弾方向の表示時間です。
    static constexpr float DAMAGE_TOTAL_SECONDS = 0.9f; //!< 最後の命中から合計を表示し続ける時間です。
    static constexpr float KILL_FEED_SECONDS = 5.0f; //!< キルログ1行の表示時間です。
    static constexpr std::size_t KILL_FEED_MAX_ENTRIES = 5; //!< キルログの最大行数です。
    static constexpr std::size_t DAMAGE_INDICATOR_MAX = 4; //!< 同時に出す被弾方向の上限です。

    /** @brief 自分の弾が与えた確定ダメージを、命中マーカーと同じ相手への合計に反映します。 */
    void NotifyHitConfirmed(ClientId _victimClientId, std::uint16_t _damage);

    /** @brief 自分が撃破したことを通知します。ヒットマーカーを撃破表示へ切り替えます。 */
    // 撃破用マーカーへ切り替え、撃破マーカーの表示時間を設定します。
    void NotifyKillConfirmed();

    /**
     * @brief 被弾したことを通知します。
     * @details 同じ攻撃者の表示を更新し、新規なら方向と寿命を登録します。上限時は残り時間が最短の表示を除きます。
     * @param[in] _attackerClientId 攻撃者です。
     * @param[in] _angleDegrees ComputeDamageIndicatorAngleで求めた画面角度です。
     */
    void NotifyDamageTaken(ClientId _attackerClientId, float _angleDegrees);

    /**
     * @brief サーバー確定の撃破をキルログへ追加します。
     * @details 攻撃者・被害者・表示寿命を末尾へ追加し、件数上限を超えた古い履歴を先頭から除きます。
     * @param[in] _killerClientId 撃破者です。
     * @param[in] _victimClientId 倒されたプレイヤーです。
     */
    void NotifyPlayerKilled(ClientId _killerClientId, ClientId _victimClientId);

    /** @brief 経過時間だけ表示を減衰させ、期限切れを取り除きます。 @param[in] _deltaSeconds 経過秒数です。 */
    void Update(float _deltaSeconds);

    /** @brief すべての表示を消します。接続を切り替えるときに呼びます。 */
    void Clear();

    /** @brief ヒットマーカーの強度を取得します。 @return 0～1の強度です。0で非表示です。 */
    // 通常命中か撃破かに応じた表示時間で残り時間を割り、0〜1の値を返します。
    float GetHitMarkerIntensity() const;

    /** @brief ヒットマーカーが撃破表示か確認します。 @return 撃破表示の場合はtrueです。 */
    // 撃破通知で立て、表示終了時に下ろすフラグを返します。
    bool IsKillMarker() const;

    /** @brief 表示中の被弾方向を取得します。 @return 古い順の指示子です。 */
    // 攻撃者別の方向と残り表示時間を保持する配列を読み取り専用参照で返します。
    const std::vector<HudDamageIndicator>& GetDamageIndicators() const;

    const HudDamageTotal& GetDamageTotal() const;

    /** @brief 表示中のキルログを取得します。 @return 古い順の行です。 */
    // 攻撃者・被害者・残り表示時間を保持する待ち行列を読み取り専用参照で返します。
    const std::deque<HudKillFeedEntry>& GetKillFeed() const;

private:
    float m_hitMarkerRemainingSeconds = 0.0f;
    float m_hitMarkerDurationSeconds = HIT_MARKER_SECONDS;
    bool m_isKillMarker = false;
    std::vector<HudDamageIndicator> m_damageIndicators;
    HudDamageTotal damageTotal;
    std::deque<HudKillFeedEntry> m_killFeed;
};

/**
 * @brief 攻撃者の位置と自分の視線から、被弾方向の画面角度を求めます。
 * @details 被害者から攻撃者へのXZ方向をatan2で角度化し、視点Yawを差し引きます。同位置なら0を返します。
 * @param[in] _victimPosition 自分のワールド位置です。
 * @param[in] _viewYawDegrees 自分の視線Yawです。0度で+Zを向きます。
 * @param[in] _attackerPosition 攻撃者のワールド位置です。
 * @return 0で画面上(前方)、90で右、180で下(真後ろ)、-180～180の角度です。
 */
float ComputeDamageIndicatorAngle(
    const Vector3& _victimPosition,
    float _viewYawDegrees,
    const Vector3& _attackerPosition);

/**
 * @brief 表示の残り時間から不透明度を求めます。
 * @details 不正値や期限切れは0とし、フェード区間の残り時間の割合を0〜1に制限して返します。
 * @param[in] _remainingSeconds 残り時間です。
 * @param[in] _durationSeconds 全体の表示時間です。
 * @param[in] _fadeSeconds 最後にフェードアウトする時間です。
 * @return 0～1の不透明度です。
 */
float ComputeHudFadeAlpha(float _remainingSeconds, float _durationSeconds, float _fadeSeconds);

/**
 * @brief キルログやスコアボードに出すプレイヤー表記を作ります。
 * @details 有効な自分のIDならYOU、表示名が届いていれば表示名、まだ届いていなければPにClientIdを付けた文字列を返します。
 * @param[in] _clientId 表記するプレイヤーです。
 * @param[in] _localClientId 自分のClientIdです。
 * @param[in] _displayName サーバーから届いた表示名です。未着なら空です。
 * @return 自分なら"YOU"、表示名があれば表示名、無ければ"P<ClientId>"です。
 */
std::string FormatHudPlayerLabel(ClientId _clientId, ClientId _localClientId, std::string_view _displayName);
