#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "12-Network/SocketPlatform.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKClientRuntime/Application/Settings/ClientOptionsSerializer.h"
#include "HKClientRuntime/Application/Profile/ClientProfileStore.h"
#include "HKGameShared/Settings/PlayerBodySettingsSerializer.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/Map/MapData.h"
#include "06-World/GameObject.h"
#include "12-Network/UDPTransport/UdpTransport.h"
#include "12-Network/Reliable/ReliableTransport.h"
#include "12-Network/LossyTransport.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

struct ClientRuntimeLobbyTest
{
    static void Require(bool _isValid, const char* _message)
    {
        if (!_isValid)
        {
            throw std::runtime_error(_message);
        }
    }

    // 同じ本人オブジェクトで入力を切り替え、敵味方・遮蔽・復活と手動復帰を検証します。
    static void RunSelfBot()
    {
        ClientRuntime runtime(nullptr, true);
        auto* local = runtime.m_world.CreateObject();
        auto* other = runtime.m_world.CreateObject();
        Require(local && other && InitializePlayerState(*local, 2) && InitializePlayerState(*other, 3), "spawn");
        local->GetTransform().m_position = {0, 1, 0};
        other->GetTransform().m_position = {0, 1, 8};
        runtime.RegisterLocalPlayerObject(local->GetId());
        runtime.m_matchStatus.mode = 1;
        runtime.m_matchStatus.ownTeam = 1;
        runtime.m_matchStatus.memberCount = 1;
        runtime.m_matchStatus.members[0] = {3, 1};

        runtime.GetAutoInput().SetStrafeEnabled(true);
        runtime.RequestAttack();
        runtime.SetBotControlled(true);
        Require(runtime.IsBotControlled() && !runtime.GetAutoInput().IsStrafeEnabled() && !runtime.m_isAttackRequested, "takeover");
        runtime.UpdateBotInput();
        Require(runtime.m_moveZ == 0 && !runtime.m_isAttackRequested, "waiting for match");

        runtime.m_isMatchStarted = true;
        for (int i = 0; i < 20; ++i) runtime.UpdateBotInput();
        Require(runtime.m_moveZ > 0 && runtime.m_isSprintHeld && !runtime.m_isAttackRequested &&
            !IsValidObjectId(runtime.m_bot->target), "ally ignored");

        runtime.m_matchStatus.members[0].team = 2;
        for (int i = 0; i < 20; ++i) runtime.UpdateBotInput();
        Require(runtime.m_isAttackRequested && !runtime.m_isSprintHeld && std::abs(runtime.m_moveX) > 0.5f, "walk fire");

        runtime.m_nametagOcclusion.Build({DirectX::BoundingOrientedBox({0, 1, 4}, {1, 2, .2f}, {0, 0, 0, 1})});
        runtime.UpdateBotInput();
        Require(!runtime.m_isAttackRequested && !IsValidObjectId(runtime.m_bot->target), "wall");
        runtime.m_nametagOcclusion.Clear();

        GetPlayerState(*local)->m_currentAmmo = 0;
        runtime.UpdateBotInput();
        Require(runtime.m_isReloadRequested && !runtime.m_isAttackRequested, "reload");

        runtime.UpdateInputModeFromLifeState(PLAYER_LIFE_STATE::DEAD);
        runtime.UpdateBotInput();
        Require(runtime.IsBotControlled() && !runtime.m_isReloadRequested && runtime.m_moveZ == 0, "dead");
        runtime.UpdateInputModeFromLifeState(PLAYER_LIFE_STATE::ALIVE);
        runtime.UpdateBotInput();
        Require(runtime.m_isReloadRequested, "resume after respawn");

        runtime.SetMenuInputActive(true);
        runtime.UpdateBotInput();
        Require(!runtime.m_isReloadRequested && runtime.m_moveX == 0 && runtime.m_moveZ == 0, "menu");
        runtime.SetMenuInputActive(false);

        runtime.SetBotControlled(false);
        KeyboardInput keyboard;
        keyboard.OnKeyDown('W');
        runtime.ReadPlayerActions(keyboard, true, .016f);
        Require(!runtime.IsBotControlled() && runtime.m_localPlayerObjectId == local->GetId() &&
            runtime.m_moveZ > .9f && !runtime.m_isAttackRequested && !runtime.m_isReloadRequested, "manual control");

        runtime.SetBotControlled(true);
        runtime.ClearDisconnectedWorld();
        Require(!runtime.IsBotControlled(), "reset on disconnect");
        std::cout << "PASS own BOT, ally, walk fire, wall, reload, respawn, menu, manual, disconnect\n";
    }

    // 実際の個人設定を使わず、旧版の読み込み・キー交換・保存・対戦入力を確認します。
    static void RunKeyBindings()
    {
        using K = ClientKeys;
        const auto file = (std::filesystem::temp_directory_path() /
            ("HKKeys-" + std::to_string(GetCurrentProcessId()) + ".hkoptions")).string();
        std::ofstream(file) << "HKCLIENT_OPTIONS 1\nmaster_volume 0.6\nmouse_sensitivity 1.25\n";
        ClientOptions options;
        Require(ClientOptionsSerializer::Load(file, options), "load old options");
        auto& keys = options.m_bindings;
        Require(keys.IsValid() && keys == K{} && keys[K::Crouch] == VK_CONTROL && keys[K::Sprint] == VK_SHIFT,
                "default keys");
        Require(!keys.Assign(K::Jump, VK_ESCAPE) && !keys.Assign(K::Crouch, VK_F3) &&
                !keys.Assign(K::Count, 'C') && keys == K{}, "reserved keys");
        Require(keys.Assign(K::Crouch, 'C') && keys.Assign(K::Sprint, 'C') &&
                keys[K::Crouch] == VK_SHIFT && keys[K::Sprint] == 'C', "swap");
        Require(keys.Assign(K::Jump, VK_XBUTTON1) && keys.Assign(K::Forward, 'I'), "rebind");
        Require(keys.Assign(K::Map, 'Q'), "debug key usable for gameplay");
        Require(keys.Assign(K::Scoreboard, 'V'), "view key usable for scoreboard");
        Require(ClientOptionsSerializer::Save(file, options), "save");
        // 旧版の視点切替とズーム設定は読み飛ばし、対戦キーだけを復元する。
        std::ofstream(file, std::ios::app)
            << "bind_view 86\nbind_zoom_in 81\nbind_zoom_out 69\nbind_zoom_out_alt 70\n";
        ClientRuntime player(nullptr, true);
        Require(ClientOptionsSerializer::Load(file, player.m_options) && player.m_options == options &&
                options.m_mouseSensitivity == 1.25f && options.m_masterVolume == 0.6f, "round trip");
        std::ofstream(file, std::ios::app) << "bind_crouch 9999\n";
        Require(ClientOptionsSerializer::Load(file, options) && keys == K{} &&
                options.m_mouseSensitivity == 1.25f, "invalid binding fallback");
        std::filesystem::remove(file);

        KeyboardInput input;
        input.OnKeyDown(VK_CONTROL);
        input.OnKeyDown('W');
        input.OnKeyDown(VK_SPACE);
        player.ReadPlayerActions(input, true, 0.016f);
        Require(!player.m_isCrouchHeld && !player.m_isJumpRequested &&
                player.m_moveX == 0 && player.m_moveZ == 0, "old bindings released");
        input.ClearAll();
        input.OnKeyDown('C');
        input.OnKeyDown('I');
        input.OnKeyDown(VK_XBUTTON1);
        player.ReadPlayerActions(input, true, 0.016f);
        Require(player.m_isSprintHeld && player.m_isJumpRequested &&
                (player.m_moveX != 0 || player.m_moveZ != 0), "new controls");
        input.OnKeyDown(VK_SHIFT);
        player.ReadPlayerActions(input, true, 0.016f);
        Require(player.m_isCrouchHeld && !player.m_isSprintHeld, "crouch priority");

        // 同時押しから着地まで保持した場合と、途中で離した場合の両方を確認する。
        auto* local = player.m_world.CreateObject();
        Require(local != nullptr, "local player");
        Require(InitializePlayerState(*local, 2), "local player state");
        MapData map;
        auto& floor = map.m_objects.emplace_back();
        floor.m_position = {0, -0.5f, 0};
        floor.m_scale = {40, 1, 40};
        StaticFieldCollision field;
        field.Build(map);
        auto& motion = GetPlayerMotionState(*local);
        auto& transform = local->GetTransform();
        constexpr float TICK_SECONDS = 1.0f / 60.0f;
        for (const bool isHeldUntilLanding : {true, false})
        {
            motion = {};
            transform.m_position = {0, 1, 0};
            PlayerCommand command;
            player.m_isJumpRequested = true;
            command.m_jump = true;
            command.m_crouch = player.ShouldCrouch(local);
            Simulation::ApplyPlayerCommandToTransform(transform, motion, command, TICK_SECONDS, &field);
            Require(motion.m_verticalVelocity > 0, "jump must win on takeoff");
            player.m_isJumpRequested = false;
            command.m_jump = false;
            input.ClearAll();
            input.OnKeyDown(VK_SHIFT);
            for (int tick = 0; tick < 120; ++tick)
            {
                if (motion.m_isGrounded)
                {
                    break;
                }
                if (!isHeldUntilLanding)
                {
                    if (motion.m_verticalVelocity < 0)
                    {
                        input.ClearAll();
                    }
                }
                player.ReadPlayerActions(input, true, TICK_SECONDS);
                command.m_crouch = player.ShouldCrouch(local);
                Simulation::ApplyPlayerCommandToTransform(transform, motion, command, TICK_SECONDS, &field);
                Require(motion.m_crouchStep == 0, "crouch in air");
            }
            Require(motion.m_isGrounded, "landing");
            command.m_crouch = player.ShouldCrouch(local);
            Simulation::ApplyPlayerCommandToTransform(transform, motion, command, TICK_SECONDS, &field);
            Require(motion.m_isCrouching == isHeldUntilLanding, "crouch after landing");
        }
        std::cout << "PASS ClientRuntime: key bindings, persistence, gameplay input, jump priority\n";
    }

    /** @brief 通常ランチャーと同じ接続経路を構成し、テスト対象のUDPだけに往復遅延を加えます。 */
    static void Configure(ClientRuntime& _runtime, const std::string& _url, const std::string& _name,
                          bool _isFailure = false, bool _openLobby = true, int _delayMs = 0,
                          const std::string& _lanHost = {})
    {
        _runtime.ConfigureFrontend(
            [](const ClientSettings&)
            {
                return std::unique_ptr<INetworkTransport>{};
            },
            {});
        _runtime.ConfigureLobby(
            _url,
            [_isFailure, _delayMs, _lanHost](const std::string& _host, std::uint16_t _port) -> std::unique_ptr<INetworkTransport>
            {
                if (_isFailure)
                {
                    return nullptr; // Deliberate real factory failure exercises its rollback path.
                }
                auto transport = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
                if (!transport->Bind(0))
                {
                    return nullptr;
                }

                if (!transport->Connect(NetworkProtocol::SERVER_CLIENT_ID, _lanHost.empty() ? _host : _lanHost, _port))
                {
                    return nullptr;
                }
                auto lossy = std::make_unique<LossyTransport>(std::move(transport));
                lossy->SetRoundTripDelay(std::chrono::milliseconds{_delayMs});
                return std::make_unique<ReliableTransport>(std::move(lossy));
            }, _lanHost);
        Require(_runtime.SetUserName(_name), "name rejected");
        Require(_runtime.Initialize(), "runtime initialization failed");
        if (_openLobby) _runtime.OpenLobby();
    }
    template <class Predicate> static void Await(const std::vector<ClientRuntime*>& _runtimes, Predicate _condition,
                                                 int _timeoutSeconds = 12)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(_timeoutSeconds);
        while (std::chrono::steady_clock::now() < deadline)
        {
            for (auto* runtime : _runtimes)
            {
                runtime->GetTimeSystem().Update();
                runtime->OnTick(runtime->GetTimeSystem().GetDeltaTime());
            }
            if (_condition())
            {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        for (auto* runtime : _runtimes)
        {
            std::cerr << "scene=" << static_cast<int>(runtime->GetScene())
                      << " lobby=" << static_cast<int>(runtime->m_lobbyState.phase)
                      << " pending=" << runtime->m_lobbyCommandPending << " status=" << runtime->m_frontendStatus
                      << " message=" << runtime->m_lobbyState.message << '\n';
        }
        throw std::runtime_error("runtime wait timed out");
    }
    /** @brief 実UDPを遮断し、通常席の自動復帰・再起動・再試行とゲストの除外を検証します。 */
    static void RunRejoin(const std::string& _url, bool _isLive = false, const std::string& _lanHost = {})
    {
        Require(PlayerBodySettingsSerializer::LoadAndApply(), "player body settings failed");
        const auto path = std::filesystem::temp_directory_path() / (UserIdUtility::ToString(UserIdUtility::Create()) + ".hkprofile");
        auto profile = std::make_shared<ClientProfileStore>();
        Require(profile->Open(path), "temporary profile failed");
        auto main = std::make_unique<ClientRuntime>(nullptr, true);
        main->ConfigureProfile(profile);
        ClientRuntime guest(nullptr, true);
        using Clock = std::chrono::steady_clock;
        const int delayMs = _isLive ? 200 : 0;
        Configure(*main, _url, "rejoin-main", false, true, delayMs, _lanHost);
        main->m_replayHistory.Configure({}, false);
        Configure(guest, _url, "rejoin-guest", false, true, 0, _lanHost);
        Await({main.get(), &guest}, [&] { return main->m_lobbyState.isConnected && guest.m_lobbyState.isConnected; });
        if (_isLive)
        {
            // テストの2席だけがロビーに入り、先客のReadyがないことを新しいロビーの状態通知で確かめる。
            Await({main.get(), &guest}, [&] { return main->m_lobbyState.participantCount >= 2 && main->m_lobbyState.readyCountByMode.has_value(); });
            Require(main->m_lobbyState.participantCount == 2 && main->m_lobbyState.readyCount == 0, "another player in live lobby");
            main->m_selectedMatchMode = guest.m_selectedMatchMode = 1;
        }
        main->JoinServer();
        guest.JoinServer();
        Await({main.get(), &guest}, [&]
        {
            return main->GetGamePhase() == CLIENT_GAME_PHASE::PLAYING &&
                   guest.GetGamePhase() == CLIENT_GAME_PHASE::PLAYING;
        }, _isLive ? 100 : 35);
        const auto id = main->GetConnection()->GetClientId();
        const auto stream = main->GetConnection()->GetSnapshotStreamId();
        const auto match = main->m_lobbyAssignment.matchId;
        const auto ticket = main->m_lobbyAssignment.joinIdentity;
        if (_isLive)
        {
            Require(guest.m_lobbyAssignment.matchId == match && !match.empty(), "test clients assigned to different matches");
            std::cout << "MATCH id=" << match << " player=" << static_cast<unsigned>(id)
                      << " udp=" << (_lanHost.empty() ? main->m_lobbyAssignment.host : _lanHost) << ":" << main->m_lobbyAssignment.port
                      << " map=" << main->GetMapName() << std::endl;
            // Ping間隔の1秒より長く離した時点で、両席の最新の実測往復時間を比較する。
            std::vector<long long> delayed, control;
            auto next = Clock::now() + std::chrono::seconds(2);
            Await({main.get(), &guest}, [&] {
                if (Clock::now() >= next && main->GetConnection() && guest.GetConnection() &&
                    main->GetConnection()->HasRtt() && guest.GetConnection()->HasRtt())
                {
                    delayed.push_back(main->GetConnection()->GetLatestRtt().count());
                    control.push_back(guest.GetConnection()->GetLatestRtt().count());
                    std::cout << "RTT control_ms=" << control.back() << " delayed_ms=" << delayed.back() << std::endl;
                    next = Clock::now() + std::chrono::milliseconds(1150);
                }
                return delayed.size() == 7;
            }, 16);
            std::sort(delayed.begin(), delayed.end());
            std::sort(control.begin(), control.end());
            std::cout << "RTT_MEDIAN injected_ms=" << delayMs << " control_ms=" << control[3] << " delayed_ms=" << delayed[3] << std::endl;
            Require(delayed[3] >= control[3] + delayMs - 35, "injected delay was not observable in game RTT");
        }
        Require(main->m_matchRejoin.CanRejoin() && !guest.m_matchRejoin.CanRejoin(), "wrong profile eligibility");
        MatchRejoinStore otherRoute;
        otherRoute.Configure(profile->GetUserId(), _url, "127.0.0.2");
        Require(!otherRoute.CanRejoin(), "reused ticket on another route");

        // 新しいソケットと差分ストリームで同じ席のSnapshotを受け取ったことを確かめる。
        const auto awaitRejoin = [&](std::uint64_t _previousStream)
        {
            const auto start = Clock::now();
            Await({main.get(), &guest}, [&]
            {
                return main->GetScene() == CLIENT_FRONTEND_SCENE::GAME &&
                       main->GetGamePhase() == CLIENT_GAME_PHASE::PLAYING && main->GetLocalPlayerSnapshot() &&
                       main->GetConnection()->GetSnapshotStreamId() != _previousStream;
            }, 28);
            Require(main->GetConnection()->GetClientId() == id && main->m_lobbyAssignment.matchId == match &&
                    main->m_lobbyAssignment.joinIdentity == ticket, "identity changed after rejoin");
            if (_isLive) std::cout << "RECOVERED player=" << static_cast<unsigned>(id) << " stream_before=" << _previousStream
                << " stream_after=" << main->GetConnection()->GetSnapshotStreamId() << " wait_ms="
                << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count() << std::endl;
        };
        auto normalFactory = main->m_lobbyTransportFactory;
        const auto drop = Clock::now();
        if (_isLive)
        {
            // 元ソケットを切り、新しい接続も8秒まで作れない回線断をこのクライアントだけに再現する。
            main->m_lobbyTransportFactory = [&, first = true](const std::string& host, std::uint16_t port) mutable
            {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-drop).count();
                if (first) std::cout << "OUTAGE first_reconnect_ms=" << elapsed << std::endl;
                first = false;
                if (elapsed < 8000) return std::unique_ptr<INetworkTransport>{};
                return normalFactory(host, port);
            };
        }
        Require(main->m_transport->UnregisterEndpoint(NetworkProtocol::SERVER_CLIENT_ID), "UDP drop failed");
        awaitRejoin(stream);
        main->m_lobbyTransportFactory = normalFactory;
        if (_isLive) Require(guest.GetGamePhase() == CLIENT_GAME_PHASE::PLAYING && guest.GetLocalPlayerSnapshot(), "control client disconnected");
        std::cout << "PASS automatic UDP rejoin with same player and new snapshot stream" << std::endl;

        // 終了したRuntimeの全状態とプロフィールロックを解放し、保存済みの資格だけで戻る。
        const auto nextStream = main->GetConnection()->GetSnapshotStreamId();
        main->Shutdown();
        main.reset();
        profile = std::make_shared<ClientProfileStore>();
        Require(profile->Open(path), "profile reopen failed");
        main = std::make_unique<ClientRuntime>(nullptr, true, "", "", "Data/Maps/ShaleDelta100.hkmap");
        main->ConfigureProfile(profile);
        Configure(*main, _url, "different-name", false, false, delayMs, _lanHost);
        Require(main->m_matchRejoin.CanRejoin(), "ticket lost on restart");
        Require(main->m_pendingFrontendAction == ClientRuntime::FRONTEND_ACTION::REJOIN, "automatic restart not scheduled");
        awaitRejoin(nextStream);
        Require(main->m_userName == "rejoin-main", "original display name lost");
        std::cout << "PASS restart with saved profile, map, name and admission" << std::endl;

        // 接続生成失敗と10秒間の無応答を順に発生させ、参加券を保ったまま自動再試行させる。
        const auto retryStream = main->GetConnection()->GetSnapshotStreamId();
        const auto factory = main->m_lobbyTransportFactory;
        int attempts = 0;
        main->m_lobbyTransportFactory = [&](const std::string& host, std::uint16_t port)
        {
            if (++attempts == 1) return std::unique_ptr<INetworkTransport>{};
            auto transport = factory(host, port);
            if (attempts == 2)
            {
                Require(transport && transport->UnregisterEndpoint(NetworkProtocol::SERVER_CLIENT_ID), "retry drop failed");
            }
            return transport;
        };
        Require(main->m_transport->UnregisterEndpoint(NetworkProtocol::SERVER_CLIENT_ID), "second UDP drop failed");
        awaitRejoin(retryStream);
        main->m_lobbyTransportFactory = factory;
        Require(attempts >= 3, "transport failure or handshake timeout was not retried");
        std::cout << "PASS automatic retry after transport failure and 10s handshake timeout" << std::endl;

        Require(guest.m_transport->UnregisterEndpoint(NetworkProtocol::SERVER_CLIENT_ID), "guest UDP drop failed");
        Await({main.get(), &guest}, [&]
        {
            return guest.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY && guest.m_lobbyState.isConnected;
        });
        Require(!guest.m_matchRejoin.CanRejoin() && !guest.GetConnection(), "guest rejoined");
        main->ReturnToLobby();
        Await({main.get(), &guest}, [&] { return main->m_lobbyState.isConnected && !main->GetConnection(); });
        MatchRejoinStore afterLeave;
        afterLeave.Configure(profile->GetUserId(), _url, _lanHost);
        Require(!afterLeave.CanRejoin() && !main->m_matchRejoin.CanRejoin(), "explicit exit retained ticket");
        guest.Shutdown();
        main->Shutdown();
        main.reset();
        profile.reset();
        std::filesystem::remove(path);
        std::filesystem::remove(path.wstring() + L".lock");
        std::cout << "PASS guest exclusion and explicit leave" << std::endl;
    }

    static void RunResults(const std::string& _url)
    {
        ClientRuntime first(nullptr, true), second(nullptr, true);
        Configure(first, _url, "result-first");
        Configure(second, _url, "result-second");
        const std::vector<ClientRuntime*> runtimes{&first, &second};

        for (int matchNumber = 1; matchNumber <= 2; ++matchNumber)
        {
            Await(runtimes, [&]
            {
                for (const auto* runtime : runtimes)
                {
                    if (!runtime->m_lobbyState.isConnected)
                    {
                        return false; // Both real JOIN replies are required before Ready.
                    }
                    if (runtime->m_lobbyState.phase != LobbyClient::Phase::Idle)
                    {
                        return false; // A previous assignment must not carry into the next match.
                    }
                }
                return true;
            });

            first.JoinServer();
            second.JoinServer();
            Await(runtimes, [&]
            {
                for (const auto* runtime : runtimes)
                {
                    if (runtime->GetGamePhase() != CLIENT_GAME_PHASE::PLAYING)
                    {
                        return false; // Wait for an authoritative started snapshot from the worker.
                    }
                }
                return true;
            });
            std::cout << "RESULT CYCLE " << matchNumber << ": real match started" << std::endl;

            Await(runtimes, [&]
            {
                for (const auto* runtime : runtimes)
                {
                    if (runtime->GetScene() != CLIENT_FRONTEND_SCENE::GAME)
                    {
                        return false; // Automatic lobby return would lose the result screen.
                    }
                    if (runtime->GetGamePhase() != CLIENT_GAME_PHASE::RESULTS)
                    {
                        return false; // No fabricated result: the real 300-second simulation must end.
                    }
                    if (runtime->GetConnection()->GetState() != CLIENT_CONNECTION_STATE::DISCONNECTED)
                    {
                        return false; // Verify the result survives the actual Go-triggered RESET.
                    }
                }
                return true;
            }, 320);

            const auto resultShownAt = std::chrono::steady_clock::now();
            Await(runtimes, [&]
            {
                for (const auto* runtime : runtimes)
                {
                    Require(runtime->HasRetainedMatchResults(), "result disappeared after RESET");
                    Require(runtime->m_localPlayerSnapshot.has_value(), "final player result missing");
                    Require(runtime->m_localPlayerSnapshot->m_isMatchWinner, "tied winner missing");
                }
                return std::chrono::steady_clock::now() - resultShownAt >= std::chrono::seconds(2);
            });
            std::cout << "PASS result cycle " << matchNumber << ": authoritative winner retained after RESET" << std::endl;

            first.ReturnToLobby();
            second.ReturnToLobby();
            // Execute the queued return before the next loop can inspect stale lobby state.
            Await(runtimes, [&]
            {
                if (first.GetScene() != CLIENT_FRONTEND_SCENE::LOBBY)
                {
                    return false;
                }
                return second.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY;
            });
        }

        for (auto* runtime : runtimes)
        {
            runtime->Shutdown();
        }
    }

    /** @brief 実試合を終了・再割り当てした後、新規ロビー接続から録画を取得して解析します。 */
    static void RunReplay(const std::string& url)
    {
        Require(PlayerBodySettingsSerializer::LoadAndApply(), "player body settings could not be loaded");
        ClientRuntime first(nullptr, true), second(nullptr, true);
        Configure(first, url, "replay-first");
        Configure(second, url, "replay-second");
        const auto historyProfile = UserIdUtility::Create();
        const auto historyDirectory = std::filesystem::current_path() / "Artifacts/GoBattle/measurements" /
            ("ReplayEndToEndHistory-" + UserIdUtility::ToString(historyProfile));
        Require(first.m_replayHistory.Configure(historyProfile, true, historyDirectory), "history could not be initialized");
        second.m_replayHistory.Configure({}, false);
        const std::vector<ClientRuntime*> players{&first, &second};
        Await(players, [&] { return first.m_lobbyState.isConnected && second.m_lobbyState.isConnected; });
        first.JoinServer();
        second.JoinServer();
        Await(players, [&]
        {
            return first.GetGamePhase() == CLIENT_GAME_PHASE::PLAYING &&
                second.GetGamePhase() == CLIENT_GAME_PHASE::PLAYING;
        }, 40);
        Require(first.m_replayHistory.GetEntries().size() == 1, "successful participation was not indexed");
        const auto entry = first.m_replayHistory.GetEntries().front();
        auto admissionToken = UserIdUtility::ToString(first.m_lobbyAssignment.joinIdentity);
        std::erase(admissionToken, '-');
        const auto secondId = second.GetConnection()->GetClientId();
        const auto firstPort = first.m_lobbyAssignment.port;
        const auto began = std::chrono::steady_clock::now();
        Await(players, [&] { return std::chrono::steady_clock::now() - began >= std::chrono::seconds(2); });
        std::cout << "REPLAY real two-player match started " << entry.matchId << std::endl;
        first.Shutdown();
        second.Shutdown();
        ReplayHistory restoredHistory;
        Require(restoredHistory.Configure(historyProfile, true, historyDirectory) &&
            restoredHistory.GetEntries().size() == 1 &&
            restoredHistory.GetEntries().front().RequestPayload() == entry.RequestPayload(),
            "new application instance could not restore replay viewing credentials");
        std::cout << "REPLAY waiting for worker reconnect grace and archive" << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(72));

        // 同じ1ワーカー構成で次の参加が成立すれば、前試合のRESETと再割り当てが完了しています。
        ClientRuntime nextFirst(nullptr, true), nextSecond(nullptr, true);
        Configure(nextFirst, url, "replay-next-first");
        Configure(nextSecond, url, "replay-next-second");
        const std::vector<ClientRuntime*> nextPlayers{&nextFirst, &nextSecond};
        Await(nextPlayers, [&] { return nextFirst.m_lobbyState.isConnected && nextSecond.m_lobbyState.isConnected; });
        nextFirst.JoinServer();
        nextSecond.JoinServer();
        Await(nextPlayers, [&]
        {
            return nextFirst.GetConnection() && nextSecond.GetConnection() &&
                nextFirst.GetConnection()->GetState() == CLIENT_CONNECTION_STATE::CONNECTED &&
                nextSecond.GetConnection()->GetState() == CLIENT_CONNECTION_STATE::CONNECTED;
        }, 40);
        Require(nextFirst.m_lobbyAssignment.matchId != entry.matchId && nextFirst.m_lobbyAssignment.port == firstPort,
            "worker was not reset and reused");
        std::cout << "REPLAY worker reset and reused " << nextFirst.m_lobbyAssignment.matchId << std::endl;

        std::string downloadedPath;
        {
            LobbyClient viewer(url);
            viewer.Submit(LobbyClient::Command::Open, "replay viewer");
            Await(nextPlayers, [&] { return viewer.Snapshot().isConnected; });
            viewer.Submit(LobbyClient::Command::ReplayManifest, entry.matchId + " " + admissionToken);
            Await(nextPlayers, [&] { return viewer.Snapshot().isReplayDownloadFailed; });
            Require(viewer.Snapshot().isConnected, "rejected battle credential disconnected replay viewer");
            const auto replayRequest = viewer.Submit(LobbyClient::Command::ReplayManifest,
                restoredHistory.GetEntries().front().RequestPayload());
            Await(nextPlayers, [&]
            {
                const auto state = viewer.Snapshot();
                if (state.completedCommand >= replayRequest && state.isReplayDownloadFailed)
                {
                    throw std::runtime_error(state.replayError);
                }
                return state.isReplayReady;
            }, 40);
            downloadedPath = viewer.Snapshot().replayPath;
            MatchReplay replay;
            std::string error;
            Require(MatchReplay::Load(downloadedPath, entry.matchId, replay, error), error.c_str());
            Require(!replay.map.m_name.empty() && replay.names.size() == 2 && replay.frames.size() > 10,
                "map or two-player timeline missing");
            Require(replay.names.contains(entry.clientId) && replay.names.contains(secondId), "viewpoint roster missing");
            const auto middle = replay.Sample(1.0f);
            Require(middle.size() == 2 && middle[0].clientId != middle[1].clientId, "two viewpoint states missing");
            const auto ending = replay.Sample(replay.Duration());
            const auto beginning = replay.Sample(0.0f);
            Require(!ending.empty() && beginning.size() == 2, "forward/backward seeking failed");
            std::cout << "PASS replay download after RESET: map=" << replay.map.m_name << " players=" << replay.names.size()
                << " frames=" << replay.frames.size() << " duration=" << replay.Duration()
                << " bytes=" << viewer.Snapshot().replayTotalBytes << " seek=0,1,end,0 history=restored view-token=verified" << std::endl;
        }
        Require(!std::filesystem::exists(downloadedPath), "temporary replay was retained after viewer shutdown");
        nextFirst.Shutdown();
        nextSecond.Shutdown();
    }

    static void Run(const std::string& _url)
    {
        ClientRuntime first(nullptr, true), second(nullptr, true), observer(nullptr, true);
        Configure(first, _url, "first");
        Configure(second, _url, "second");
        Configure(observer, _url, "observer");
        const std::vector<ClientRuntime*> runtimes{&first, &second, &observer};
        Await(runtimes,
              [&]
              {
                  return first.m_lobbyState.participantCount == 3 && second.m_lobbyState.isConnected &&
                         observer.m_lobbyState.isConnected;
              });
        first.JoinServer();
        second.JoinServer();
        Await(runtimes,
              [&]
              {
                  return first.GetScene() == CLIENT_FRONTEND_SCENE::GAME &&
                         second.GetScene() == CLIENT_FRONTEND_SCENE::GAME;
              });
        Require(first.GetConnection()->GetState() == CLIENT_CONNECTION_STATE::CONNECTED,
                "first lacks real UDP handshake");
        Require(second.GetConnection()->GetState() == CLIENT_CONNECTION_STATE::CONNECTED,
                "second lacks real UDP handshake");
        Require(observer.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY && !observer.GetConnection(),
                "non-ready observer entered battle");
        Await(runtimes,
              [&]
              {
                  return first.m_lobbyState.isBattleTransferred && second.m_lobbyState.isBattleTransferred;
              });
        const auto oldPlayer = first.m_lobbyState.playerId;
        // Drive the real lobby-failure branch after a proven UDP connection.
        // A closed loopback port fails without touching the active battle socket.
        first.m_lobby = std::make_unique<LobbyClient>("tcp://127.0.0.1:1");
        first.m_lobbyRevision = 0;
        first.m_lobby->Submit(LobbyClient::Command::Open, "first");
        Await(runtimes,
              [&]
              {
                  return first.m_lobbyState.phase == LobbyClient::Phase::Failed;
              });
        Require(first.GetScene() == CLIENT_FRONTEND_SCENE::GAME &&
                    first.GetConnection()->GetState() == CLIENT_CONNECTION_STATE::CONNECTED,
                "lobby error tore down proven UDP battle");
        first.m_lobby = std::make_unique<LobbyClient>(_url);
        first.m_lobbyRevision = 0;
        first.ReturnToLobby();
        second.ReturnToLobby();
        Await(runtimes,
              [&]
              {
                  return first.m_lobbyState.isConnected && first.m_lobbyState.playerId != oldPlayer &&
                         second.m_lobbyState.isConnected;
              });
        Require(first.m_lobbyState.phase == LobbyClient::Phase::Idle &&
                    first.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY,
                "return did not start idle");
        // One client cannot create a transport; the other sends real UDP to a
        // bound, nonresponding port and must roll back after the runtime's 10s limit.
        const auto blackhole = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        Require(blackhole != INVALID_SOCKET, "blackhole socket failed");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Require(bind(blackhole, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "blackhole bind failed");
        int length = sizeof(address);
        Require(getsockname(blackhole, reinterpret_cast<sockaddr*>(&address), &length) == 0,
                "blackhole address failed");
        const auto port = ntohs(address.sin_port);
        first.m_lobbyTransportFactory = [](const std::string&, std::uint16_t)
        {
            return std::unique_ptr<INetworkTransport>{};
        };
        second.m_lobbyTransportFactory = [port](const std::string&, std::uint16_t) -> std::unique_ptr<INetworkTransport>
        {
            auto udp = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
            if (!udp->Bind(0))
            {
                return nullptr;
            }

            if (!udp->Connect(NetworkProtocol::SERVER_CLIENT_ID, "127.0.0.1", port))
            {
                return nullptr;
            }
            return std::make_unique<ReliableTransport>(std::move(udp));
        };
        first.JoinServer();
        second.JoinServer();
        Await(runtimes,
              [&]
              {
                  return first.m_frontendStatus == "Could not create a connection." &&
                         second.m_frontendStatus == "Connection timed out." && !first.m_lobbyCommandPending &&
                         !second.m_lobbyCommandPending && first.m_lobbyState.phase == LobbyClient::Phase::Idle &&
                         second.m_lobbyState.phase == LobbyClient::Phase::Idle;
              });
        closesocket(blackhole);
        Require(first.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY && second.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY &&
                    first.m_lobbyState.isConnected && second.m_lobbyState.isConnected,
                "failure lost lobby TCP");
        std::cout << "PASS ClientRuntime: transport failure and real 10s UDP timeout return connected Idle\n";
        for (auto* runtime : runtimes)
        {
            runtime->ReturnToTitle();
        }
        Await(runtimes,
              [&]
              {
                  return first.GetScene() == CLIENT_FRONTEND_SCENE::TITLE &&
                         second.GetScene() == CLIENT_FRONTEND_SCENE::TITLE &&
                         observer.GetScene() == CLIENT_FRONTEND_SCENE::TITLE;
              });
        for (auto* runtime : runtimes)
        {
            runtime->Shutdown();
        }
        std::cout
            << "PASS ClientRuntime: two real UDP handshakes, GAME transition, idle observer, TCP transfer ACK, fresh Idle return\n";
    }
};

// 引数で選択したクライアントの検証を実行し、失敗を終了コードに反映します。
int main(int _argc, char** _argv)
{
    if (_argc < 2)
    {
        return 2;
    }
    try
    {
        if (_argc == 2 && std::string(_argv[1]) == "--self-bot")
        {
            ClientRuntimeLobbyTest::RunSelfBot();
            return 0;
        }
        if (_argc == 2 && std::string(_argv[1]) == "--key-bindings")
        {
            ClientRuntimeLobbyTest::RunKeyBindings();
            return 0;
        }
        if ((_argc == 3 || _argc == 4) && std::string(_argv[2]) == "--rejoin-live")
        {
            ClientRuntimeLobbyTest::RunRejoin(_argv[1], true, _argc == 4 ? _argv[3] : "");
            return 0;
        }
        if (_argc == 3)
        {
            if (std::string(_argv[2]) == "--rejoin")
            {
                ClientRuntimeLobbyTest::RunRejoin(_argv[1]);
                return 0;
            }
            if (std::string(_argv[2]) == "--replay")
            {
                ClientRuntimeLobbyTest::RunReplay(_argv[1]);
                return 0;
            }
            if (std::string(_argv[2]) != "--results")
            {
                return 2; // Reject unrecognized modes rather than silently skipping the intended test.
            }
            ClientRuntimeLobbyTest::RunResults(_argv[1]);
        }
        else
        {
            ClientRuntimeLobbyTest::Run(_argv[1]);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
