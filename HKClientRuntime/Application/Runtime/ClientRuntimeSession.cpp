#include <format>
#include "ClientRuntime.h"
#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>
#include "02-Debug/Logger.h"
#include "HKClientRuntime/Application/Profile/ClientProfileStore.h"
#include "HKClientRuntime/Application/Settings/ClientSettingsSerializer.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/Map/MapCatalog.h"
#include "12-Network/UserName.h"
#include "12-Network/NetworkProtocol.h"
#include "HKClientRuntime/Presentation/Player/Rendering/PlayerRendererComponent.h"

// ロビー操作と接続プロフィール・画面遷移要求の処理。

/**
 * @brief ロビーと対戦接続の生成処理を設定します。
 * @param[in] url TLS証明書の照合にも使うロビーURLです。
 * @param[in] transportFactory 割り当てられた対戦先へのTransport生成処理です。
 * @param[in] _lanHost 空欄なら通常経路、指定時はロビーへのLAN IPv4です。
 */
void ClientRuntime::ConfigureLobby(std::string url,
    std::function<std::unique_ptr<INetworkTransport>(const std::string&, std::uint16_t)> transportFactory,
    std::string _lanHost)
{
    LobbyClient::TcpSettings settings;
    m_replayLobbyUrl = url;
    m_replayLanHost = _lanHost;
    m_historyProfile = m_profile;
    if (m_historyProfile && m_historyProfile->IsReady())
    {
        m_replayHistory.Configure(m_historyProfile->GetUserId(), true);
    }
    else
    {
        m_replayHistory.Configure({}, false);
    }
    settings.lanHost = std::move(_lanHost);
    m_lobby = std::make_unique<LobbyClient>(std::move(url), std::move(settings));
    if (m_lobby->IsTcp() && m_historyProfile && m_historyProfile->IsReady())
    {
        m_matchRejoin.Configure(m_historyProfile->GetUserId(), m_replayLobbyUrl, m_replayLanHost);
    }
    m_lobbyTransportFactory = std::move(transportFactory);
    // 対戦接続にはロビーの参加券を使う。通常起動で読み込んだ表示名はそのまま使う。
    m_profile.reset();
    m_hasProfileFailure = false;
    if (!m_historyProfile)
    {
        m_userName = "Guest";
    }
    m_frontendStatus.clear();
    m_frontendEndpointLabel = "Assigned by lobby";
}

void ClientRuntime::UpdateLobby()
{
    if (!m_lobby || m_isRejoining)
    {
        // 試合復帰中は、終了中のロビーから届く通知で参加券や表示名を上書きしない。
        return;
    }

    auto state = m_lobby->Snapshot();
    if (state.revision == m_lobbyRevision && !(m_lobby->IsTcp() && state.phase == LobbyClient::Phase::Assigned && state.isMapReady && m_lobbyConnectRequested))
    {
        // 通常は新しい版だけを処理する。マップ準備完了後の接続要求はロビー側の新着通知がなくても進める。
        return;
    }

    m_lobbyRevision = state.revision;
    m_lobbyState = state;

    if (state.completedCommand >= m_lobbyCommandPending)
    {
        // この画面の要求に対応する応答が届いたので、次の操作を受け付けられる。
        m_lobbyCommandPending = 0;
    }

    if (m_lobby->IsTcp())
    {
        if (!state.playerName.empty())
        {
            // 退出後に遅れて届いたロビー名で、タイトルの名前入力を上書きしない。
            if (m_frontendScene != CLIENT_FRONTEND_SCENE::TITLE)
            {
                m_userName = state.playerName;
            }
        }

        if (state.phase == LobbyClient::Phase::Failed)
        {
            m_frontendStatus = state.message;

            if (m_connection)
            {
                if (m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
                {
                    // 実UDP接続が成立済みなら、ロビーTCPのACK喪失で戦闘まで切断しない。
                    isLobbyTransferPending = true;
                    m_lobbyConnectRequested = false;
                    m_lobbyJoinPending = false;

                    // 下のロビー復帰処理はUDPも破棄するため、成立済み戦闘ではここで終える。
                    return;
                }
            }

            // UDPが未成立なら古い割り当てを捨て、ロビーで再接続できる状態へ戻す。
            m_lobbyAssignment = {};
            m_lobbyConnectRequested = false;
            m_lobbyJoinPending = false;
            isLobbyTransferPending = false;
            if (m_frontendScene != CLIENT_FRONTEND_SCENE::TITLE)
            {
                // タイトルへ戻った直後に届く遅延通知では、勝手にロビーを開き直さない。
                ReturnToLobby();
            }
        }
        else
        {
            bool isIdleNotificationApplicable = false;
            // 新しい操作の結果を待つ間は、先に届いたIdle通知で割り当てを消さない。
            if (state.phase == LobbyClient::Phase::Idle)
            {
                if (!m_lobbyCommandPending)
                {
                    isIdleNotificationApplicable = true;
                }
            }
            if (isIdleNotificationApplicable)
            {
                const bool wasAssigned = !m_lobbyAssignment.matchId.empty();
                m_lobbyAssignment = {};
                m_lobbyConnectRequested = false;
                m_lobbyJoinPending = false;
                if (wasAssigned)
                {
                    if (!isLobbyTransferPending)
                    {
                        // サーバーが割り当てを解除したため、進行中の戦闘接続を中断する。
                        ReturnToLobby();
                    }
                }
            }
            else
            {
                if (state.phase == LobbyClient::Phase::Assigned)
                {
                    if (!state.isBattleTransferred)
                    {
                        m_lobbyAssignment = state;
                        // マップを取得してから、対戦用ワールドの読み込みと指紋の照合を済ませる。
                        if (!state.isMapReady)
                        {
                            m_frontendStatus = state.isMapDownloadFailed ? state.mapError :
                                "マップ取得中 " + std::to_string(state.mapReceivedBytes) + " / " + std::to_string(state.mapTotalBytes) + " bytes";
                            if (state.isMapDownloadFailed && m_lobbyConnectRequested)
                            {
                                m_lobbyConnectRequested = false;
                                m_lobbyJoinPending = false;
                                m_lobby->Submit(LobbyClient::Command::BattleFailed, state.matchId);
                            }
                            return;
                        }
                        if (state.mapFingerprint != m_mapFingerprint)
                        {
                            if (!m_lobbyConnectRequested) { return; }
                            if (!IsMapLoading())
                            {
                                // 同じ割り当てでの読み込みは1回に限り、失敗後はロビーへ通知する。
                                if (m_lobbyMapLoadAttempt != state.matchId)
                                {
                                    m_lobbyMapLoadAttempt = state.matchId;
                                    if (RequestMapChange(state.mapPath)) { return; }
                                }
                                m_frontendStatus = "取得したマップを読み込めません。";
                                m_lobbyConnectRequested = false;
                                m_lobby->Submit(LobbyClient::Command::BattleFailed, state.matchId);
                            }
                            return;
                        }
                        if (m_lobbyConnectRequested)
                        {
                            if (!m_lobbyCommandPending)
                            {
                                if (!IsMapLoading())
                                {
                                    if (m_frontendScene == CLIENT_FRONTEND_SCENE::LOBBY)
                                    {
                                        // サーバー確定・操作応答・アセット準備が揃ってから、一度だけUDP接続を要求する。
                                        m_lobbyConnectRequested = false;
                                        m_lobbyJoinPending = true;
                                        m_frontendEndpointLabel = state.host + ":" + std::to_string(state.port);
                                        m_pendingFrontendAction = FRONTEND_ACTION::JOIN;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // TCPはpush通知で完結する。以下の旧HTTP専用の再参加・結果処理へ混ぜない。
        return;
    }
    {
        bool isNewBattleAssignment = false;
        // HTTPでは割り当て済みのほか、すでに対戦中の状態でも再接続先を得られる。
        if (state.phase == LobbyClient::Phase::Assigned)
        {
            isNewBattleAssignment = true;
        }
        else
        {
            if (state.phase == LobbyClient::Phase::Playing)
            {
                isNewBattleAssignment = true;
            }
        }
        if (isNewBattleAssignment)
        {
            m_lobbyAssignment = state;
            if (m_lobbyConnectRequested)
            {
                if (!m_lobbyCommandPending)
                {
                    if (m_frontendScene == CLIENT_FRONTEND_SCENE::LOBBY)
                    {
                        if (!IsMapLoading())
                        {
                            m_lobbyConnectRequested = false;
                            m_lobbyJoinPending = true;
                            m_frontendEndpointLabel = state.host + ":" + std::to_string(state.port);
                            m_pendingFrontendAction = FRONTEND_ACTION::JOIN;
                        }
                    }
                }
            }
        }
        else if (state.phase == LobbyClient::Phase::Result)
        {
            m_lobbyResult = "MATCH RESULT\n" + LobbyClient::FormatMatchResult(state.message);
            m_frontendStatus.clear();
            m_lobbyConnectRequested = false;
            m_lobbyJoinPending = false;
            m_lobbyAssignment = {};
            m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Leave);
            if (m_frontendScene != CLIENT_FRONTEND_SCENE::TITLE)
            {
                ReturnToLobby();
            }
        }
        else if (state.phase == LobbyClient::Phase::Failed)
        {
            m_frontendStatus = state.message;
            m_lobbyConnectRequested = false;
            m_lobbyJoinPending = false;
            // Keep the last capability in RAM so a transient HTTP failure can rejoin.
            if (state.remoteFailure)
            {
                m_lobbyAssignment = {};
                m_lobbyCommandPending =
                    m_lobby->Submit(LobbyClient::Command::Leave);
            }
            else
            {
                if (state.associationExpired)
                {
                    m_lobbyAssignment = {};
                    m_lobbyCommandPending =
                        m_lobby->Submit(LobbyClient::Command::Open);
                }
            }
            if (m_frontendScene != CLIENT_FRONTEND_SCENE::TITLE)
            {
                ReturnToLobby();
            }
        }
        else
        {
            if (state.phase == LobbyClient::Phase::Idle)
            {
                if (!m_lobbyCommandPending)
                {
                    m_lobbyAssignment = state;
                    m_lobbyConnectRequested = false;
                    m_lobbyJoinPending = false;
                    if (m_connection)
                    {
                        if (m_connection->GetState() != CLIENT_CONNECTION_STATE::DISCONNECTED)
                        {
                            ReturnToLobby();
                        }
                    }
                }
            }
        }
    }
}

// 復帰中は初回入場失敗を送らず、接続の状態に応じてロビーへ戻します。
void ClientRuntime::FailLobbyBattleJoin()
{
    if (m_isRejoining)
    {
        // 元の試合は入場済み。初回参加失敗を送ると有効な参加券が取り消される。
        m_lobbyJoinPending = false;
        ReturnToLobby();
        return;
    }
    // TCPロビーから割り当てられた接続で、成功報告へ進む前の失敗だけを通知する。
    if (!m_lobby)
    {
        return;
    }

    if (!m_lobby->IsTcp())
    {
        return;
    }

    if (m_lobbyAssignment.matchId.empty())
    {
        return;
    }

    if (isLobbyTransferPending)
    {
        return;
    }

    // 参加権の取り消しはサーバーへ依頼する。ロビーTCP自体は保ち、応答でIdleを確定する。
    m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::BattleFailed, m_lobbyAssignment.matchId);
    m_lobbyAssignment = {};
    m_lobbyConnectRequested = false;
    m_lobbyJoinPending = false;
    ReturnToLobby();
}

void ClientRuntime::CancelLobbyMatch()
{
    if (!m_lobby)
    {
        ReturnToLobby();

        // 直接UDP経路には取り消すReady登録がないため、画面復帰だけで終える。
        return;
    }

    if (m_lobby->IsTcp())
    {
        if (!m_lobbyCommandPending)
        {
            if (m_lobbyState.phase == LobbyClient::Phase::Queued)
            {
                // 応答待ちの重複操作と予約後の解除を送らず、キュー待機中だけ解除を要求する。
                m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Cancel);
            }
        }

        // 解除が予約より先に届いたかはサーバーが決めるため、ここでIdleに変更しない。
        return;
    }
    auto command = LobbyClient::Command::Leave;
    if (m_lobbyAssignment.matchId.empty())
    {
        command = LobbyClient::Command::Cancel;
    }
    m_lobbyCommandPending = m_lobby->Submit(command);
    m_lobbyConnectRequested = false;
    m_lobbyJoinPending = false;
    m_lobbyAssignment = {};
    ReturnToLobby();
}

void ClientRuntime::ConfigureFrontend(
    std::function<std::unique_ptr<INetworkTransport>(const ClientSettings&)> _transportFactory,
    ClientConnectionProfiles _profiles)
{
    m_frontendTransportFactory = std::move(_transportFactory);
    m_connectionProfiles = std::move(_profiles);
    const ClientConnectionProfile* selected = m_connectionProfiles.Find(m_connectionProfiles.m_selectedProfile);
    if (selected != nullptr)
    {
        m_frontendEndpointLabel = selected->m_settings.GetEndpointLabel();
    }
    m_isFrontendEnabled = static_cast<bool>(m_frontendTransportFactory);
    if (m_isFrontendEnabled)
    {
        m_frontendScene = CLIENT_FRONTEND_SCENE::TITLE;
    }
    else
    {
        m_frontendScene = CLIENT_FRONTEND_SCENE::GAME;
    }
    // 製品の画面ではデバッグパネルを既定で隠し、F3で開けるようにします。
    m_isBuiltInDebugGuiVisible = !m_isFrontendEnabled;
    SetMenuInputActive(m_isFrontendEnabled);
}

bool ClientRuntime::CanChangeConnectionProfile() const
{
    // 接続先と照合中のマップや、これから始まるJOINの設定を途中で差し替えません。
    if (m_lobby || !m_isFrontendEnabled || m_frontendScene != CLIENT_FRONTEND_SCENE::LOBBY
        || m_isPreparingPlayerAssets || IsMapLoading() || m_rejoinAfterMapChange
        || m_pendingFrontendAction != FRONTEND_ACTION::NONE)
    {
        return false;
    }
    return !m_connection || m_connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED;
}

bool ClientRuntime::SelectConnectionProfile(ClientConnectionProfileId _profileId)
{
    if (!CanChangeConnectionProfile())
    {
        return false;
    }
    const ClientConnectionProfile* profile = m_connectionProfiles.Find(_profileId);
    if (profile == nullptr || !profile->m_isConfigured)
    {
        m_frontendStatus = "This connection profile has no configured address.";
        return false;
    }
    if (_profileId == m_connectionProfiles.m_selectedProfile)
    {
        return true;
    }
    // 保存に失敗した場合は現在の選択を保ち、画面表示だけが先に変わらないようにします。
    if (!ClientSettingsSerializer::SaveConnectionChoice(_profileId))
    {
        m_frontendStatus = "Could not save the connection choice. The previous choice is unchanged.";
        return false;
    }
    m_connectionProfiles.m_selectedProfile = _profileId;
    m_frontendEndpointLabel = profile->m_settings.GetEndpointLabel();
    m_confirmedEndpointLabel.clear();
    m_frontendStatus.clear();
    m_autoMapRetries = 0;
    Logger::Info("[HKClient] Connection profile: " + std::string(profile->GetLabel())
        + " / " + m_frontendEndpointLabel);
    return true;
}

/** @brief 現在のHKClient画面を取得する関数です。 */
// タイトル・ロビー・ゲームのうち、現在選ばれている画面状態を返します。
CLIENT_FRONTEND_SCENE ClientRuntime::GetScene() const
{
    return m_frontendScene;
}

/** @brief 現在の試合画面内の進行状態を取得する関数です。 */
// 終了済みなら結果、開始済みなら試合中、それ以外なら待機を返します。
CLIENT_GAME_PHASE ClientRuntime::GetGamePhase() const
{
    if (m_isMatchEnded)
    {
        return CLIENT_GAME_PHASE::RESULTS;
    }
    if (m_isMatchStarted)
    {
        return CLIENT_GAME_PHASE::PLAYING;
    }
    return CLIENT_GAME_PHASE::WAITING;
}

/** @brief 次フレームの先頭でロビーを開くよう要求する関数です。 */
// フロントエンド有効時にロビーを開く操作を保存し、後続の画面遷移処理へ渡します。
void ClientRuntime::OpenLobby()
{
    if (m_isFrontendEnabled)
    {
        if (!SetUserName(m_userName))
        {
            m_frontendStatus = "有効なプレイヤー名を入力してください。";

            // 登録できない名前ではJOINが成立しないため、タイトルに残して修正を促す。
            return;
        }

        // サーバーが重複名を調整する前に、本人がタイトルで確定した名前を保存する。
        if (m_historyProfile)
        {
            if (m_userName != m_historyProfile->GetPlayerName())
            {
                if (!m_historyProfile->SavePlayerName(m_userName))
                {
                    m_frontendStatus = m_historyProfile->GetError();
                    return;
                }
            }
        }
        m_pendingFrontendAction = FRONTEND_ACTION::OPEN_LOBBY;
    }
}

/** @brief 次フレームの先頭で接続を開始するよう要求する関数です。 */
// フロントエンドが有効でプロフィールが正常な場合だけ、参加操作を保留します。
void ClientRuntime::JoinServer()
{
    m_lobbyMapLoadAttempt.clear();
    if (m_lobby)
    {
        if (m_lobbyCommandPending)
        {
            return;
        }

        if (IsMapLoading())
        {
            return;
        }
        m_frontendStatus.clear();
        if (m_lobbyState.phase == LobbyClient::Phase::Failed)
        {
            m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Open, m_userName);

            // 先に新しい参加IDを取得する必要があるため、この操作ではReadyを続けて送らない。
            return;
        }

        if (m_lobbyState.phase == LobbyClient::Phase::Closed)
        {
            m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Open, m_userName);

            // 先に新しい参加IDを取得する必要があるため、この操作ではReadyを続けて送らない。
            return;
        }
        if (!m_lobbyAssignment.matchId.empty())
        {
            m_lobbyConnectRequested = true;
            m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Rejoin);
        }
        else if (m_lobbyState.phase == LobbyClient::Phase::Idle)
        {
            // Defer preparation to frame start: its progress callback renders UI.
            m_pendingFrontendAction = FRONTEND_ACTION::MATCHMAKE;
        }
        else
        {
            return;
        }
        return;
    }
    if (m_isFrontendEnabled)
    {
        if (!m_hasProfileFailure)
        {
            if (!IsMapLoading())
            {
                m_autoMapRetries = 0;
                m_pendingFrontendAction = FRONTEND_ACTION::JOIN;
            }
        }
    }
}

/**
 * @brief 接続で使用するプロファイルを設定する関数です。
 * @details プロフィール保存先を保持して利用可能か確認し、正常なら保存済みの名前、異常ならエラー状態を設定します。
 * @param[in] _profile 接続中も排他ロックを保持する共有プロファイルです。nullptrでは一時ゲストIDを使用します。
 */
void ClientRuntime::ConfigureProfile(std::shared_ptr<ClientProfileStore> _profile)
{
    m_profile = std::move(_profile);
    m_hasProfileFailure = m_profile != nullptr && !m_profile->IsReady();
    if (m_hasProfileFailure)
    {
        m_frontendStatus = m_profile->GetError();
        if (m_frontendStatus.empty())
        {
            m_frontendStatus = "Could not open the client profile.";
        }
        return;
    }

    if (m_profile)
    {
        if (m_profile->GetPlayerName().empty())
        {
            m_userName = "Guest";
        }
        else
        {
            m_userName = m_profile->GetPlayerName();
        }
    }
}

/**
 * @brief ロビーで送信するユーザー名を設定する関数です。
 * @details 接続中の変更を拒否し、正規化と検証を通った名前を次回参加時の要求名として保持します。
 * @param[in] _userName 前後空白を除いた送信候補です。
 * @return 未接続かつ有効な名前を設定できた場合はtrueです。
 */
bool ClientRuntime::SetUserName(const std::string& _userName)
{
    if (m_connection.has_value()
        && m_connection->GetState() != CLIENT_CONNECTION_STATE::DISCONNECTED)
    {
        return false;
    }

    const std::string normalizedName = UserNamePolicy::NormalizeRequestedName(_userName);
    if (!UserNamePolicy::ValidateRequestedName(normalizedName))
    {
        return false;
    }

    m_userName = normalizedName;
    return true;
}

/** @brief ロビーで送信するユーザー名を取得する関数です。 */
// プロフィールまたは名前変更で設定した、現在の要求名を参照で返します。
const std::string& ClientRuntime::GetPlayerName() const
{
    return m_userName;
}

/** @brief 次フレームの先頭で切断してロビーへ戻るよう要求する関数です。 */
// フロントエンド有効時に退出先をロビーとして保存し、後続処理で切断と画面遷移を行います。
void ClientRuntime::ReturnToLobby()
{
    if (m_isFrontendEnabled)
    {
        if (m_frontendScene == CLIENT_FRONTEND_SCENE::GAME || m_isRejoining)
        {
            m_matchRejoin.Forget();
            m_isRejoining = false;
        }
        m_pendingFrontendAction = FRONTEND_ACTION::RETURN_TO_LOBBY;
    }
}

/** @brief 次フレームの先頭で切断してタイトルへ戻るよう要求する関数です。 */
// フロントエンド有効時に退出先をタイトルとして保存し、後続処理で切断と画面遷移を行います。
void ClientRuntime::ReturnToTitle()
{
    if (m_isFrontendEnabled)
    {
        if (m_isRejoining || m_frontendScene == CLIENT_FRONTEND_SCENE::GAME)
        {
            m_matchRejoin.Forget();
            m_isRejoining = false;
        }
        m_pendingFrontendAction = FRONTEND_ACTION::RETURN_TO_TITLE;
    }
}

// 一時的な無応答は復帰期限まで再試行し、明示的な拒否・不一致では接続を打ち切ります。
void ClientRuntime::HandleHandshakeFailure()
{
    if (m_isRejoining && m_nextRejoinAttempt != std::chrono::steady_clock::time_point{}) return;
    const auto reason = m_connection->GetConnectFailureReason();
    if (m_isRejoining && reason == CONNECT_FAILURE_REASON::NO_RESPONSE)
    {
        m_nextRejoinAttempt = std::chrono::steady_clock::now() + std::chrono::seconds{1};
        return;
    }
    if (reason != CONNECT_FAILURE_REASON::NONE || m_frontendStatus.empty())
    {
        m_frontendStatus = ClientConnection::GetConnectFailureMessage(reason);
    }
    FailLobbyBattleJoin();
    ReturnToLobby();
}

// 自分で退出した場合やサーバー側の終了・追放通知では復帰しません。
void ClientRuntime::HandleBattleDisconnect()
{
    if (m_pendingFrontendAction != FRONTEND_ACTION::NONE) return;
    if (m_connection->GetLastDisconnectReason() == DISCONNECT_REASON::TIMEOUT &&
        m_matchRejoin.CanRejoin() && m_matchRejoin.GetAssignment().matchId == m_lobbyAssignment.matchId)
    {
        m_pendingFrontendAction = FRONTEND_ACTION::REJOIN;
        return;
    }
    if (m_frontendStatus.empty()) m_frontendStatus = "Connection lost.";
    ReturnToLobby();
}

// 入場済みの参加券でGoBattleに直接再接続し、ロビーの新しい予約を作らずに元の席へ戻ります。
void ClientRuntime::BeginMatchRejoin()
{
    if (!m_matchRejoin.CanRejoin())
    {
        m_frontendStatus = "試合への復帰期限が過ぎました。";
        ReturnToLobby();
        return;
    }
    CloseReplay();
    if (m_isSettingsOpen) CloseSettings();
    EndFrontendSession();
    m_isTitleMenuOpen = false;
    m_isFrontendPauseMenu = false;
    m_frontendScene = CLIENT_FRONTEND_SCENE::LOBBY;
    SetMenuInputActive(true);
    m_isRejoining = true;
    // 全員切断時のサーバー側猶予に合わせ、再試行ごとに期限を延長しない。
    m_rejoinDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{60};
    m_nextRejoinAttempt = {};
    isLobbyTransferPending = true;
    m_lobbyConnectRequested = false;
    m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Leave);
    m_lobbyAssignment = m_matchRejoin.GetAssignment();
    m_userName = m_lobbyAssignment.playerName;
    m_frontendStatus.clear();
    if (m_mapFingerprint != m_lobbyAssignment.mapFingerprint)
    {
        const auto path = MapCatalog::FindByFingerprint(m_lobbyAssignment.mapFingerprint);
        if (path.empty() || !RequestMapChange(path))
        {
            m_frontendStatus = "前の試合のマップを読み込めません。";
            FailLobbyBattleJoin();
            return;
        }
        m_rejoinAfterMapChange = true;
        return;
    }
    m_lobbyJoinPending = true;
    m_pendingFrontendAction = FRONTEND_ACTION::JOIN;
}

/**
 * @brief キュー済みのフロントエンド遷移を安全なフレーム先頭で実行する関数です。
 * @details 参加時は名前とプロファイルを確認してTransportと接続を作り直し、Handshakeを開始します。退出時は接続を終了します。
 */
void ClientRuntime::ProcessFrontendAction()
{
    if (m_isRejoining && m_pendingFrontendAction == FRONTEND_ACTION::NONE)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= m_rejoinDeadline || !m_matchRejoin.CanRejoin())
        {
            m_frontendStatus = "試合に再接続できませんでした。";
            ReturnToLobby();
        }
        else if (m_nextRejoinAttempt != std::chrono::steady_clock::time_point{} && now >= m_nextRejoinAttempt)
        {
            m_nextRejoinAttempt = {};
            m_lobbyJoinPending = true;
            m_pendingFrontendAction = FRONTEND_ACTION::JOIN;
        }
    }
    const FRONTEND_ACTION action = std::exchange(m_pendingFrontendAction, FRONTEND_ACTION::NONE);
    if (!m_isFrontendEnabled)
    {
        return;
    }

    if (action == FRONTEND_ACTION::NONE)
    {
        return;
    }

    if (action == FRONTEND_ACTION::REJOIN)
    {
        BeginMatchRejoin();
        return;
    }

    if (action == FRONTEND_ACTION::MATCHMAKE)
    {
        if (!m_lobby)
        {
            return;
        }

        if (m_lobbyCommandPending)
        {
            return;
        }

        if (IsMapLoading())
        {
            return;
        }

        if (m_lobbyState.phase != LobbyClient::Phase::Idle)
        {
            return;
        }

        if (m_frontendScene != CLIENT_FRONTEND_SCENE::LOBBY)
        {
            return;
        }

        if (!SetUserName(m_userName))
        {
            return;
        }
        // Complete expensive local assets before reserving a server slot.
        if (!PreparePlayerAssets())
        {
            return;
        }

        if (m_pendingFrontendAction != FRONTEND_ACTION::NONE)
        {
            return;
        }
        m_lobbyResult.clear();
        m_lobbyConnectRequested = true;
        m_autoMapRetries = 0;
        std::string modePayload;
        if (m_lobby->IsTcp() && m_selectedMatchMode != 0)
        {
            modePayload = std::to_string(m_selectedMatchMode);
        }
        m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Ready, modePayload);
        return;
    }

    if (action == FRONTEND_ACTION::JOIN)
    {
        if (m_lobby)
        {
            if (!m_lobbyJoinPending)
            {
                return;
            }
        }
        m_lobbyJoinPending = false;
        if (m_isRejoining && (!m_matchRejoin.CanRejoin() || m_lobbyAssignment.mapFingerprint != m_mapFingerprint))
        {
            m_frontendStatus = "前の試合の参加券またはマップを確認できません。";
            FailLobbyBattleJoin();
            return;
        }
        // ロビーで未接続のときだけ参加を開始し、連打で進行中の接続を作り直さないようにします。
        if (IsMapLoading())
        {
            return;
        }

        if (m_frontendScene != CLIENT_FRONTEND_SCENE::LOBBY)
        {
            return;
        }

        if (m_connection.has_value())
        {
            if (m_connection->GetState() != CLIENT_CONNECTION_STATE::DISCONNECTED)
            {
                return;
            }
        }
        if (!SetUserName(m_userName))
        {
            m_frontendStatus = "Enter a valid user name before joining.";
            return;
        }
        if (!m_lobby)
        {
            if (m_hasProfileFailure)
            {
                return;
            }
        }
        // 参加に使う表示名を保存できたことを確認してから、既存セッションの終了と新しい接続の準備へ進めます。
        bool isPlayerNameSaved = true;
        if (!m_lobby)
        {
            if (m_profile)
            {
                isPlayerNameSaved = m_profile->SavePlayerName(m_userName);
            }
        }
        if (!isPlayerNameSaved)
        {
            m_frontendStatus = m_profile->GetError();
            if (m_frontendStatus.empty())
            {
                m_frontendStatus = "Could not save the player name.";
            }
            return;
        }
        EndFrontendSession();
        // サーバーの無通信監視は、初回FBX読み込みが終わってから開始させます。
        if (!PreparePlayerAssets())
        {
            FailLobbyBattleJoin();

            // 戦闘表示に必要な準備が揃わないため、参加権を解放して接続開始を中止する。
            return;
        }
        if (m_pendingFrontendAction != FRONTEND_ACTION::NONE)
        {
            return;
        }
        // 参加ごとに新しいTransportを作り、前の接続の候補経路や再送状態を引き継がないようにします。
        std::unique_ptr<INetworkTransport> transport;
        if (m_lobby)
        {
            transport = m_lobbyTransportFactory(m_lobbyAssignment.host, m_lobbyAssignment.port);
        }
        else
        {
            const ClientConnectionProfile* selected = m_connectionProfiles.Find(m_connectionProfiles.m_selectedProfile);
            if (selected == nullptr)
            {
                m_frontendStatus = "Choose a configured connection profile before joining.";
                return;
            }

            if (!selected->m_isConfigured)
            {
                m_frontendStatus = "Choose a configured connection profile before joining.";
                return;
            }
            transport = m_frontendTransportFactory(selected->m_settings);
        }
        if (!transport)
        {
            if (m_isRejoining)
            {
                // 回線が戻るまではソケットの生成自体が失敗する場合もある。
                m_nextRejoinAttempt = std::chrono::steady_clock::now() + std::chrono::seconds{1};
                return;
            }
            Logger::Error("[ClientRuntime] Frontend transport factory returned null.");
            m_frontendStatus = "Could not create a connection.";
            FailLobbyBattleJoin();
            m_frontendScene = CLIENT_FRONTEND_SCENE::LOBBY;

            // Transportを生成できずHandshakeを送れないため、接続成功へ進めない。
            return;
        }

        m_connection.reset();
        m_transport = std::move(transport);
        if (!CreateConnection())
        {
            Logger::Error("[ClientRuntime] Could not configure the requested connection.");
            m_frontendStatus = "Could not configure the connection.";
            FailLobbyBattleJoin();

            // 接続の識別情報などを確定できず、正しいHandshakeを構成できないため中止する。
            return;
        }
        // 識別情報の設定後にHandshakeを開始し、応答待ちの間はロビーを表示してゲーム操作を止めます。
        m_connection->StartConnecting();
        if (m_isRejoining && m_connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTING)
        {
            m_frontendStatus = "試合への再接続を開始できません。";
            FailLobbyBattleJoin();
            return;
        }
        m_frontendStatus.clear();
        m_frontendHandshakeSeconds = 0.0f;
        m_frontendScene = CLIENT_FRONTEND_SCENE::LOBBY;
        m_isFrontendPauseMenu = false;
        SetMenuInputActive(true);
        m_hudSystem.ResetTimer();
        return;
    }

    if (action == FRONTEND_ACTION::OPEN_LOBBY)
    {
        // 本編のカメラと照明を復元してからロビーへ移る。
        CloseReplay();
        m_isTitleMenuOpen = false;
        EndFrontendSession();
        m_frontendScene = CLIENT_FRONTEND_SCENE::LOBBY;
        if (m_lobby)
        {
            m_frontendStatus.clear();
            isLobbyTransferPending = false;
            m_lobbyAssignment = {};
            m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Open, m_userName);
        }
    }
    else
    {
        EndFrontendSession();
        if (action == FRONTEND_ACTION::RETURN_TO_TITLE)
        {
            m_isTitleMenuOpen = false;
            m_isTitleReplayUnavailable = false;
            if (m_lobby)
            {
                m_lobby->Submit(LobbyClient::Command::Leave);
                m_lobbyAssignment = {};
                m_lobbyConnectRequested = false;
            }
            m_frontendScene = CLIENT_FRONTEND_SCENE::TITLE;
            if (m_historyProfile)
            {
                m_userName = m_historyProfile->GetPlayerName();
            }
        }
        else
        {
            m_frontendScene = CLIENT_FRONTEND_SCENE::LOBBY;
            if (m_lobby)
            {
                if (m_lobby->IsTcp())
                {
                    if (isLobbyTransferPending)
                    {
                        // 戦闘からの帰還は新しいロビー参加とし、以前のReadyや参加IDを使い回さない。
                        isLobbyTransferPending = false;
                        m_lobbyAssignment = {};
                        m_lobbyCommandPending = m_lobby->Submit(LobbyClient::Command::Open, m_userName);
                    }
                }
            }
        }
    }
    m_isFrontendPauseMenu = false;
    SetMenuInputActive(true);
}

/**
 * @brief 現在のTransportへ接続を作り直し、プロファイルのUserIdと表示名を設定する関数です。
 * @details TransportへClientConnectionを作り、プロファイルまたは一時UserIdとゲスト区分・表示名を設定します。
 * @return 識別情報を設定できた場合はtrueを返します。
 */
bool ClientRuntime::CreateConnection()
{
    if (!m_transport)
    {
        return false;
    }
    m_connection.emplace(*m_transport, NetworkProtocol::SERVER_CLIENT_ID, NetworkProtocol::PROTOCOL_VERSION);
    const UserId* userId = &m_ephemeralUserId;
    if (m_profile)
    {
        userId = &m_profile->GetUserId();
    }
    const bool isGuest = !m_profile;
    if (m_lobby)
    {
        if (!m_lobbyAssignment.matchId.empty())
        {
            userId = &m_lobbyAssignment.joinIdentity;
        }
    }
    // 設定に失敗した時点で止め、不完全な識別情報で接続を始めないようにします。
    if (!m_connection->SetExpectedMapFingerprint(m_mapFingerprint))
    {
        return false;
    }
    bool isGuestIdentity = isGuest;
    if (m_lobby)
    {
        isGuestIdentity = true;
    }
    if (!m_connection->SetIdentity(*userId, isGuestIdentity))
    {
        return false;
    }
    return m_connection->SetUserName(m_userName);
}

/**
 * @brief 接続済みセッションを終了してTransportを破棄できる状態へ戻す関数です。
 * @details 接続済みなら切断通知とACK待ちを行い、同期状態とTransportを破棄します。識別情報は次回参加時に設定します。
 */
void ClientRuntime::EndFrontendSession()
{
    CancelMapChange();
    if (m_connection.has_value()
        && m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        m_connection->Disconnect(DISCONNECT_REASON::CLIENT_SHUTDOWN, true);
        DrainReliable();
    }
    // 切断通知の待機後に同期・予測・演出を消し、HUDの時刻基準を戻します。
    ClearDisconnectedWorld();
    if (m_connection.has_value())
    {
        if (m_connection->GetConnectFailureReason() == CONNECT_FAILURE_REASON::MAP_MISMATCH)
        {
            // 接続オブジェクト破棄後もF3で直前の不一致を確認できるようにする。
            lastConnectionDiagnostic = std::format("client={:016x} server={:016x}",
                m_connection->GetExpectedMapFingerprint(), m_connection->GetServerMapFingerprint());
        }
    }
    m_connection.reset();
    // 次のJOINで選択した設定から作り直すため、古い宛先と再送待ちも破棄します。
    m_transport.reset();
    m_confirmedEndpointLabel.clear();
    m_frontendHandshakeSeconds = 0.0f;
    m_hudSystem.ResetTimer();
}
