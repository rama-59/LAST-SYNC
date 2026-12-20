#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "01-Core/ClientId.h"
#include "HKClientRuntime/Presentation/UI/Hud/HudFeedback.h"
#include "HKClientRuntime/Presentation/UI/Hud/BattleRoyaleMap.h"
#include "HKClientRuntime/Network/Connection/NetworkQuality.h"
#include "HKClientRuntime/Presentation/UI/Layout/UiLayout.h"
#include "HKClientRuntime/Presentation/UI/Rendering/UiRenderer.h"

class ClientRuntime;
class ClientConnection;

/** @brief UIエディタがHUDへ差し込むモック値です。 */
struct HudMockValues
{
    int m_hp = 75;
    int m_ammo = 18;
    bool m_isReloading = false;
    float m_reloadFraction = 0.5f;
    std::uint32_t m_clockMilliseconds = 180000U;
    std::string m_centerText = "WAITING FOR MATCH START";
    std::string m_resultText = "VICTORY";
    bool m_showCombatFeedback = true; //!< ヒットマーカー・被弾方向・キルログの見本を表示する場合はtrueです。
};

/** @brief サーバー確定値をデータ駆動HUDとして描画します。 */
class HudSystem final
{
public:
    /** @brief HUDレイアウトを読み込みます。 */
    bool Initialize();
    /** @brief 確定した戦場を地図表示に反映します。 */
    void SetMapTerrain(const MapData& _map) { m_battleRoyaleMap.SetTerrain(_map); }
    /** @brief HUDと画像キャッシュを破棄します。 */
    void Shutdown();
    /** @brief 接続セッション切替時にHUDの試合タイマー受信基準を破棄します。 */
    // 接続・ClientId・Snapshot件数・受信した試合状態を初期化し、受信基準時刻を取り直します。
    void ResetTimer();
    /** @brief 現在のクライアント状態をHUDへ描画します。
    * @details 受信したHP・弾薬・試合状態に補間した残り時間と戦闘通知を組み合わせ、レイアウトへ渡して描画します。
     * @param[in] _clientRuntime 描画するクライアント状態です。
     * @param[in] _isMenuOverlayVisible ポーズメニュー中は試合用HUDを隠します。 */
    void Render(const ClientRuntime& _clientRuntime, bool _isMenuOverlayVisible = false, float _topInset = 0.0f);
    /** @brief 戦闘フィードバックの状態を取得します。 @return 命中・被弾・撃破の表示状態です。 */
    // 命中・撃破・被弾通知の表示状態を保持するオブジェクトを変更可能な参照で返します。
    HudFeedbackState& GetFeedback();
    /** @brief 戦闘フィードバックを経過時間だけ減衰させます。 @param[in] _deltaSeconds 経過秒数です。 */
    // 経過秒数をHudFeedbackStateへ渡し、各通知を減衰・終了させます。
    void UpdateFeedback(float _deltaSeconds);
    /** @brief HKGameが所有するレイアウトで編集セッションを開始します。 */
    void BeginEditSession(UiLayout* _layout);
    /** @brief 編集セッションを終了して製品レイアウトへ戻します。 */
    void EndEditSession();
    /** @brief 編集中に表示するHUD状態を設定します。 */
    void SetForcedState(std::optional<HUD_STATE> _state);
    /** @brief 編集中に表示するHUD値を設定します。 */
    void SetMockValues(const HudMockValues& _mock);
    /** @brief 現在描画対象のレイアウトを取得します。 */
    const UiLayout& GetActiveLayout() const;
    /** @brief 選択オーバーレイ用の共通描画器を取得します。 */
    UiRenderer& GetUiRenderer();
    /** @brief 最後にHUDへ渡した描画値を取得します。 */
    const UiDrawContext& GetLastDrawContext() const;
    /** @brief スクリーン点にある最前面の表示要素を取得します。 */
    int HitTestTopmost(ImVec2 _screenPoint) const;
    /** @brief 指定要素が現在の描画状態で表示中かつ操作対象かを確認します。 */
    bool IsElementInteractable(int _index) const;
    /** @brief 指定要素の回転前スクリーン矩形を取得します。 */
    UiRect GetElementScreenRect(int _index);
    /** @brief 指定要素の回転済み四隅を取得します。 */
    bool GetElementScreenCorners(int _index, ImVec2 _outCorners[4]);

private:
    /**
     * @brief 新しいSnapshot値を検出して補間タイマーの基準を更新します。
     * @details 接続先・受信件数・試合値の変化を検出して値と受信時刻を保存し、切断時は基準を消します。
     * @param[in] _clientRuntime サーバー確定Snapshotを保持するクライアント実行状態です。
     */
    void UpdateTimerBase(const ClientRuntime& _clientRuntime);

    bool m_isInitialized = false;
    const ClientConnection* m_lastTimerConnection = nullptr;
    ClientId m_lastTimerClientId = INVALID_CLIENT_ID;
    std::uint64_t m_lastSnapshotReceivedCount = 0;
    std::uint32_t m_receivedRemainingMilliseconds = 0;
    bool m_receivedIsMatchStarted = false;
    bool m_receivedIsMatchPaused = false;
    bool m_receivedIsMatchEnded = false;
    std::chrono::steady_clock::time_point m_remainingReceivedAt{};
    UiLayout m_layout;
    UiRenderer m_uiRenderer;
    UiLayout* m_editLayout = nullptr;
    std::optional<HUD_STATE> m_forcedState;
    HudMockValues m_mockValues;
    UiDrawContext m_lastDrawContext;
    HudFeedbackState m_feedback;
    BattleRoyaleMap m_battleRoyaleMap;
    SnapshotLossWindow m_lossWindow; //!< 通信状態表示に使う直近5秒のロス記録です。
};

