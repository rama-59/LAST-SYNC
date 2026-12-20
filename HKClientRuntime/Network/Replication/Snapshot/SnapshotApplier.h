#pragma once

#include "HKGameShared/World/PlayerState.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <unordered_map>

#include "01-Core/ObjectId.h"
#include "HKGameShared/World/WorldSnapshot.h"
#include "AdaptiveInterpolationDelay.h"

class GameObject;
class GameWorld;


/**
 * @brief サーバーから受信したWorldSnapshotをクライアントのGameWorldへ反映するクラスです。
 */
class SnapshotApplier
{
    // 実通信試験で受信値が表示処理へ届いたことを確認する。実行時の公開 API は増やさない。
    friend struct ClientRuntimeLobbyTest;
public:
    /**
     * @brief Snapshotから生成したGameObjectへ初期化処理を行う関数型です。
     */
    using ObjectCreatedFunc = std::function<void(GameObject&)>;

public:
    /**
     * @brief SnapshotApplierを生成します。
     * @details メンバーの初期値に従い、ID対応・履歴・補間状態を空の状態で開始します。
     */
    SnapshotApplier() = default;

    /**
     * @brief SnapshotApplierを破棄します。
     * @details 保持する履歴や対応表を解放します。GameWorld内のオブジェクトの破棄予約はClearが担当します。
     */
    ~SnapshotApplier() = default;

    /**
     * @brief WorldSnapshotをGameWorldへ反映します。
     * @param[in,out] _world 反映先のGameWorldです。
     * @param[in] _snapshot 反映するWorldSnapshotです。
     * @return 反映した場合はtrue、古いSnapshotとして破棄した場合はfalseを返します。
     * @note 未知のObjectIdは生成、既知のObjectIdはTransformまたはPlayer状態を反映し、
     *       Snapshotから消えたObjectIdは破棄予約します。
     */
    bool Apply(GameWorld& _world, const WorldSnapshot& _snapshot);

    /**
     * @brief Snapshot間の描画用Transformをフレーム時間に合わせて補間します。
     * @details 遅らせた再生Tickの前後を補間し、履歴より先は上限付きで外挿します。残る表示誤差を補正して描画へ反映します。
     * @param[in,out] _world 補間結果を反映するGameWorldです。
     * @param[in] _deltaTime 前回描画フレームからの経過時間です。
     */
    void UpdateInterpolation(GameWorld& _world, float _deltaTime);

    /** @brief 描画時刻の観戦対象の照準を取得します。生存中のサンプルがなければ出力を保持します。 */
    bool TryGetPlaybackPlayerAim(ClientId _clientId, float& _yawDegrees, float& _pitchDegrees) const;

    /**
     * @brief 現在の再生Tickに対応する他プレイヤーの離散モーション状態を取得します。
     * @details ローカルIDを逆引きし、表示時刻に対応するSnapshotから接地状態と鉛直速度を補間せず取得します。
     * @param[in] _localObjectId 検索するローカルGameObjectのObjectIdです。
     * @param[out] _out 取得したモーション状態です。
     * @return 履歴から取得できた場合はtrue、ローカル予測対象または未追跡の場合はfalseです。
     */
    bool TryGetPlaybackPlayerMotion(
        ObjectId _localObjectId,
        PlayerMotionState& _out) const;

    /**
     * @brief 他プレイヤーの表示遅延と小さなズレの補正速度を変更します。
     * @details 遅延と速度を許容範囲へ制限し、再生開始済みなら次回更新時に再生Tickを設定し直します。
     * @param[in] _delayMilliseconds 過去Snapshotを再生する遅延時間です。
     * @param[in] _correctionSpeed 追加補正へ許可する最大速度です。
     */
    void SetRemoteInterpolationSettings(
        std::uint32_t _delayMilliseconds,
        float _correctionSpeed);

    /**
     * @brief 補間遅延の自動調整を有効または無効にします。
     * @details 有効化時はその時点の遅延から調整を始めるため表示位置は飛びません。
     *          無効化時はサーバー設定の固定遅延へ戻すため、次回更新時に再生位置を設定し直します。
     * @param[in] _isEnabled 自動調整する場合はtrueです。
     */
    void SetAdaptiveDelayEnabled(bool _isEnabled);

    /**
     * @brief 補間遅延の自動調整が有効かを取得します。
     * @return 有効な場合はtrueです。
     */
    bool IsAdaptiveDelayEnabled() const { return m_isAdaptiveDelayEnabled; }

    /**
     * @brief 最新の通信統計で自動調整の遅延を更新します。
     * @details 自動調整が無効なら何もしません。UpdateInterpolationより前に毎フレーム呼びます。
     * @param[in] _jitterSeconds 平滑化したSnapshot到着間隔の揺らぎです。
     * @param[in] _deltaTime 前回描画フレームからの経過時間です。
     */
    void UpdateAdaptiveDelay(float _jitterSeconds, float _deltaTime);

    /**
     * @brief 現在の再生に使う補間遅延を取得します。
     * @return 自動調整が有効ならその遅延、無効ならサーバー設定の遅延(秒)です。
     */
    float GetEffectiveDelaySeconds() const;

    /**
     * @brief 自動調整が直近に求めた目標遅延を取得します。
     * @return 目標遅延(秒)です。
     */
    float GetAdaptiveTargetDelaySeconds() const { return m_adaptiveDelay.GetTargetSeconds(); }

    /**
     * @brief Snapshotから生成したGameObjectへ実行する初期化処理を設定します。
     * @details 受け取った関数を保存し、以降のSnapshot適用でオブジェクトを新規生成した直後に呼び出します。
     * @param[in] _func 生成直後に実行する処理です。解除する場合はnullptrを指定します。
     * @note 描画Componentの追加など、06-Worldに依存させたくない処理を外から差し込むために使います。
     */
    void SetObjectCreatedCallback(ObjectCreatedFunc _func);

    /**
     * @brief Snapshotの直接上書きから除外するローカル予測対象を設定します。
     * @details 予測対象のIDを更新し、旧対象と新対象の補間状態を消して通常の描画補間から切り離します。
     * @param[in] _serverObjectId ローカル予測するサーバー側ObjectIdです。解除時はINVALID_OBJECT_IDです。
     */
    void SetLocallyPredictedObject(ObjectId _serverObjectId);

    /**
     * @brief 反映済みのオブジェクト対応と最終Tickを初期化します。
     * @details ID対応表・履歴・補間状態・Tickを初期値へ戻します。GameWorldのオブジェクトは破棄しません。
     */
    void Reset();

    /**
     * @brief 追跡中のGameObjectをすべて破棄予約して状態を初期化する。
     * @details 追跡中の全ローカルオブジェクトを破棄予約してから、Resetで対応表と履歴を消します。
     */
    void Clear(GameWorld& _world);

    /**
     * @brief サーバーのObjectIdに対応するローカルのObjectIdを検索します。
     * @details サーバーIDを対応表で検索し、見つからなければINVALID_OBJECT_IDを返します。
     * @param[in] _serverObjectId 検索するサーバー側のObjectIdです。
     * @return 対応するローカルのObjectIdを返します。未生成の場合はINVALID_OBJECT_IDを返します。
     */
    ObjectId FindLocalObject(ObjectId _serverObjectId) const;

    /**
     * @brief 最後に反映したSnapshotのTickを取得します。
     * @details Applyが最後に受理したSnapshotのTickを返します。
     * @return 最後に反映したTickを返します。未反映の場合は0を返します。
     */
    std::uint32_t GetLastAppliedTick() const;
    bool HasAppliedSnapshot() const { return m_hasApplied; }

    /**
     * @brief Snapshotから生成したGameObject数を取得します。
     * @details サーバーIDとローカルIDの対応表に登録されている件数を返します。
     * @return 現在保持しているオブジェクト対応数を返します。
     */
    std::size_t GetTrackedObjectCount() const;

    /**
     * @brief 保持中のWorldSnapshot履歴数を取得します。
     * @details 補間用に保持しているSnapshot履歴の件数を返します。
     * @return 最大1200msの範囲で保持している履歴数です。
     */
    std::size_t GetSnapshotHistoryCount() const;

    /**
     * @brief 最新Snapshotと現在の再生位置の差を取得します。
     * @details 補間更新時に記録した最新Tickから再生Tickを引いた値を返します。外挿中は負になることがあります。
     * @return 最新Snapshotを基準にした再生遅延Tickです。未来を再生中の場合は負数です。
     */
    float GetPlaybackDelayTicks() const;

    /**
     * @brief セッション中に観測した最大の再生遅延を取得します。
     * @details 補間更新で記録してきた再生遅延の最大値をTick単位で返します。
     * @return 観測した再生遅延の最大Tick数です。
     */
    float GetMaximumPlaybackDelayTicks() const;

    /**
     * @brief 現在のSnapshot再生Tickを取得します。
     * @details 描画補間の基準となる再生時刻を、小数を含むTick値で返します。
     * @return 現在描画に使用している再生Tickです。
     */
    double GetPlaybackTick() const;

    /**
     * @brief 保持中の最新SnapshotのTickを取得します。
     * @details 履歴末尾のTickを返し、まだ履歴がなければ0を返します。
     * @return 最新SnapshotのサーバーTickです。履歴が空の場合は0です。
     */
    std::uint32_t GetNewestSnapshotTick() const;

private:
    /**
     * @brief 1オブジェクト分のSnapshot描画補間状態です。
     */
    struct InterpolationState
    {
        Transform m_previousDesired; //!< 前フレームに履歴から求めた基準Transformです。
        bool m_hasPreviousDesired = false; //!< PreviousDesiredが利用可能な場合はtrueです。
    };

    static constexpr float SIMULATION_TICKS_PER_SECOND = 60.0f;
    static constexpr float SNAPSHOT_HISTORY_SECONDS = 1.2f;
    static constexpr float MAX_EXTRAPOLATION_SECONDS = 0.1f;
    static constexpr float PLAYBACK_CATCH_UP_THRESHOLD_SECONDS = 0.2f;
    static constexpr float MAX_PLAYBACK_CATCH_UP_RATE = 4.0f;
    static constexpr float IMMEDIATE_CORRECTION_DISTANCE = 0.5f;
    static constexpr float MAX_REMOTE_PLAYER_SPEED = 5.0f;
    static constexpr double ADAPTIVE_SLEW_GAIN = 2.0; //!< 目標とのずれ1秒あたりに変える再生速度の割合です。
    static constexpr double MAX_ADAPTIVE_SLEW_RATE = 0.1; //!< 自動調整で再生速度を変える最大割合です。

    /**
     * @brief Snapshotに含まれなくなったGameObjectを破棄予約します。
     * @details 今回のSnapshotに含まれるIDを集め、含まれない追跡対象を破棄予約してID対応と補間状態を消します。
     * @param[in,out] _world 破棄予約するGameWorldです。
     * @param[in] _snapshot 判定に使うWorldSnapshotです。
     */
    void DestroyMissingObjects(GameWorld& _world, const WorldSnapshot& _snapshot);

    /**
     * @brief 現在の再生Tickを挟むSnapshotを取得します。
     * @details 再生Tick以上の最初の履歴を探して前後を返し、履歴範囲外なら両方に同じ端のSnapshotを返します。
     * @param[out] _before 再生Tick以前のSnapshotです。最古より前では最古を返します。
     * @param[out] _after 再生Tick以後のSnapshotです。最新より後では最新を返します。
     * @return 履歴がある場合はtrueです。
     */
    bool FindPlaybackSnapshotBracket(
        const WorldSnapshot*& _before,
        const WorldSnapshot*& _after) const;

private:
    ObjectCreatedFunc m_objectCreatedFunc; //!< Snapshotから生成したGameObjectへ実行する初期化処理です。
    std::unordered_map<ObjectId, ObjectId> m_localObjectIds; //!< サーバーObjectIdからローカルObjectIdへの対応です。
    std::unordered_map<ObjectId, InterpolationState> m_interpolationStates; //!< サーバーObjectId別の描画補間状態です。
    std::deque<WorldSnapshot> m_snapshotHistory; //!< サーバーTick順に保持するWorldSnapshot履歴です。
    ObjectId m_locallyPredictedServerObjectId = INVALID_OBJECT_ID; //!< クライアント予測で管理するサーバーObjectIdです。
    // 絶対Tickが2^24を超えても小数Tickを保持します。floatでは刻み幅が2 Tickになり、高FPSで加算が消えます。
    double m_playbackTick = 0.0; //!< 遅延表示で現在再生しているサーバーTickです。
    float m_remoteInterpolationDelaySeconds = 0.1f; //!< 他プレイヤーを過去表示する時間です。
    float m_remoteCorrectionSpeed = 2.5f; //!< 小さな表示ズレへ追加する最大補正速度です。
    AdaptiveInterpolationDelay m_adaptiveDelay; //!< 通信統計から決める補間遅延です。
    bool m_isAdaptiveDelayEnabled = false; //!< 補間遅延を自動調整する場合はtrueです。
    bool m_hasPlaybackTick = false; //!< 再生Tickを初期化済みの場合はtrueです。
    bool m_isPlaybackResetRequested = false; //!< 設定変更後に再生位置を即時更新する場合はtrueです。
    float m_playbackDelayTicks = 0.0f; //!< 最新Snapshotと再生位置の現在の差です。
    float m_maximumPlaybackDelayTicks = 0.0f; //!< セッション中に観測した再生遅延の最大値です。
    float m_playbackTelemetryElapsedSeconds = 0.0f; //!< 再生遅延ログの経過時間です。
    std::uint32_t m_lastAppliedTick = 0; //!< 最後に反映したSnapshotのTickです。
    bool m_hasApplied = false; //!< 一度でもSnapshotを反映したかを示すフラグです。
};
