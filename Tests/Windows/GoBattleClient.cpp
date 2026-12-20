#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "12-Network/SocketPlatform.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKClientRuntime/Application/Profile/ClientProfileStore.h"
#include "HKGameShared/Settings/PlayerBodySettingsSerializer.h"
#include "12-Network/UDPTransport/UdpTransport.h"
#include "12-Network/Reliable/ReliableTransport.h"
#include "12-Network/NullTransport.h"
#include "12-Network/LossyTransport.h"
#include "06-World/GameObject.h"
#include "12-Network/Serializer/HandshakeSerializer.h"
#include "imgui/imgui.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>
#include "ShotTraceVisuals.h"
#include "ShotTraceGpu.h"
#include "MapDownloadCacheTests.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "11-Component/02-Renderer/RendererComponent.h"

// 既存の friend を使い、画面とキーボードだけを省いて実際の Runtime を進める。
struct ClientRuntimeLobbyTest
{
    static void LobbyProfileNames(const std::filesystem::path& _profilePath)
    {
        Require(!std::filesystem::exists(_profilePath), "test requires a fresh profile path");
        const auto startClient = [](const std::shared_ptr<ClientProfileStore>& _profile)
        {
            auto runtime = std::make_unique<ClientRuntime>(nullptr, true, "", "", "Data/Maps/Default.hkmap");
            runtime->ConfigureProfile(_profile);
            runtime->ConfigureFrontend([](const ClientSettings&)
            {
                return std::unique_ptr<INetworkTransport>{};
            }, {});
            runtime->ConfigureLobby("tcp://127.0.0.1:1", {});
            return runtime;
        };
        {
            auto profile = std::make_shared<ClientProfileStore>();
            Require(profile->Open(_profilePath), "could not create test profile");
            auto mainClient = startClient(profile);
            Require(mainClient->GetPlayerName() == "Player", "fresh main client must start as Player");
            Require(mainClient->SetUserName("  テスト01  "), "could not enter player name");
            mainClient->OpenLobby();
            Require(mainClient->m_pendingFrontendAction == ClientRuntime::FRONTEND_ACTION::OPEN_LOBBY, "open lobby");
            Require(profile->GetPlayerName() == "テスト01", "requested name must be saved before joining");

            // ロビーで重複回避用の名前を受け取っても、タイトルでは本人が決めた名前に戻す。
            mainClient->m_userName = "テスト01 (2)";
            mainClient->ReturnToTitle();
            mainClient->ProcessFrontendAction();
            Require(mainClient->GetPlayerName() == "テスト01", "temporary lobby name reached title");

            auto guest = startClient(nullptr);
            Require(guest->GetPlayerName() == "Guest", "guest must start as Guest");
            Require(guest->SetUserName("Guest 1"), "review guest name");
            guest->OpenLobby();
            Require(guest->GetPlayerName() == "Guest 1", "numbered guest name lost");
        }
        auto restored = std::make_shared<ClientProfileStore>();
        Require(restored->Open(_profilePath), "could not reopen test profile");
        Require(startClient(restored)->GetPlayerName() == "テスト01", "restarted main client lost saved name");
        std::cout << "PASS lobby names: new main, saved name, restart, guest and numbered guest\n";
    }

    /** @brief 実録リプレイを非表示DirectX描画先で開き、視点・操作・GPU出力を検証します。 */
    static void ReplayGpu(const std::filesystem::path& path, const std::string& matchId)
    {
        using Microsoft::WRL::ComPtr;
        constexpr int width = 1280, height = 720;
        const HWND window = CreateWindowExW(0, L"STATIC", L"Owned replay render test", WS_POPUP,
            0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Require(window != nullptr, "hidden replay window creation failed");
        struct WindowCleanup { HWND handle; ~WindowCleanup() { DestroyWindow(handle); } } cleanup{window};
        ClientRuntime runtime(nullptr, true, {}, {}, "Data/Maps/Default.hkmap");
        auto& renderer = runtime.m_renderSystem;
        Require(renderer.Initialize(window, width, height), "replay renderer initialization failed");
        DebugGuiSystem gui;
        Require(gui.Initialize(window), "replay GUI initialization failed");
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
        // ウィンドウ生成を省いた後は通常クライアントと同じ描画用マップを作ります。
        runtime.m_isHeadless = false;
        PlayerBodyDimensions body;
        Require(PlayerBodySettingsSerializer::Load("Data/Settings/PlayerBody.hksettings", body) && PlayerBody::Set(body), "replay body load");
        auto replay = std::make_unique<MatchReplay>();
        std::string error;
        if (!MatchReplay::Load(path, matchId, *replay, error)) throw std::runtime_error(error);
        Require(replay->names.size() >= 2 && replay->Duration() > 1, "replay smoke requires a multi-player recording");
        renderer.GetCamera().Update();
        const auto originalCamera = renderer.GetCamera().GetPos();
        runtime.m_replayMatch = matchId;
        runtime.m_isReplayOpen = true;
        runtime.OpenReplayWorld(std::move(replay));
        for (int attempt = 0; runtime.m_isReplayPreparing && attempt < 512; ++attempt) runtime.UpdateReplay(0);
        Require(runtime.m_replayWorld && !runtime.m_isReplayPreparing, "replay map preparation failed");
        Require(runtime.m_replayActors.size() >= 2, "initial replay actors missing");
        runtime.m_isReplayPlaying = false;
        runtime.m_replayTime = 0.5f;
        runtime.UpdateReplay(0);
        const auto sample = runtime.m_replay->Sample(runtime.m_replayTime);
        const auto firstPlayer = std::find_if(sample.begin(), sample.end(), [](const auto& player) { return (player.flags & 16) && !player.life; });
        Require(firstPlayer != sample.end(), "connected replay player missing");
        const auto capture = [&]()
        {
            ComPtr<ID3D11RenderTargetView> view;
            GetContext()->OMGetRenderTargets(1, view.GetAddressOf(), nullptr);
            Require(view != nullptr, "replay render target missing");
            ComPtr<ID3D11Resource> resource;
            view->GetResource(resource.GetAddressOf());
            ComPtr<ID3D11Texture2D> texture;
            Require(SUCCEEDED(resource.As(&texture)), "replay render texture query failed");
            D3D11_TEXTURE2D_DESC description{};
            texture->GetDesc(&description);
            description.Usage = D3D11_USAGE_STAGING;
            description.BindFlags = 0;
            description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            description.MiscFlags = 0;
            ComPtr<ID3D11Texture2D> staging;
            Require(SUCCEEDED(GetDevice()->CreateTexture2D(&description, nullptr, staging.GetAddressOf())), "replay staging texture failed");
            GetContext()->CopyResource(staging.Get(), texture.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            Require(SUCCEEDED(GetContext()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "replay GPU readback failed");
            std::vector<unsigned char> pixels(width * height * 4);
            for (int row = 0; row < height; ++row)
                memcpy(pixels.data() + row * width * 4, static_cast<unsigned char*>(mapped.pData) + row * mapped.RowPitch, width * 4);
            GetContext()->Unmap(staging.Get(), 0);
            return pixels;
        };
        const auto draw = [&](bool world, bool controls)
        {
            Require(renderer.BeginFrame(width, height), "replay begin frame failed");
            if (world)
            {
                renderer.RenderShadowDepth(*runtime.m_replayWorld);
                renderer.DrawWorld(*runtime.m_replayWorld);
                runtime.DrawReplayEffects();
            }
            renderer.ResolveSceneToBackBuffer();
            if (controls)
            {
                gui.BeginFrame(false);
                runtime.RenderReplayPanel();
                gui.EndFrame();
            }
            return capture();
        };
        const auto difference = [](const auto& first, const auto& second)
        {
            std::uint64_t total = 0;
            for (std::size_t index = 0; index < first.size(); ++index)
                total += static_cast<std::uint64_t>(std::abs(int(first[index]) - int(second[index])));
            return total;
        };
        const std::filesystem::path outputDirectory = "Artifacts/GoBattle/measurements/replay-visual";
        std::filesystem::create_directories(outputDirectory);
        const auto save = [&](const char* name, std::vector<unsigned char> pixels)
        {
            for (std::size_t index = 0; index < pixels.size(); index += 4) std::swap(pixels[index], pixels[index + 2]);
            BITMAPFILEHEADER file{};
            file.bfType = 0x4d42;
            file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
            file.bfSize = file.bfOffBits + static_cast<DWORD>(pixels.size());
            BITMAPINFOHEADER bitmap{};
            bitmap.biSize = sizeof(bitmap);
            bitmap.biWidth = width;
            bitmap.biHeight = -height;
            bitmap.biPlanes = 1;
            bitmap.biBitCount = 32;
            std::ofstream output(outputDirectory / name, std::ios::binary);
            output.write(reinterpret_cast<const char*>(&file), sizeof(file));
            output.write(reinterpret_cast<const char*>(&bitmap), sizeof(bitmap));
            output.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
            Require(output.good(), "replay preview write failed");
        };
        const auto blank = draw(false, false);
        const auto overview = draw(true, false);
        Require(difference(blank, overview) > 100000, "replay map not visible on GPU");
        for (const auto& [id, object] : runtime.m_replayActors)
            runtime.m_replayWorld->FindObject(object)->GetComponent<RendererComponent>()->SetEnabled(false);
        const auto withoutActors = draw(true, false);
        const auto actorDifference = difference(overview, withoutActors);
        Require(actorDifference > 0, "replay actors not visible on GPU");
        runtime.UpdateReplay(0);
        draw(true, true);
        const auto overviewControls = draw(true, true);
        Require(difference(overview, overviewControls) > 10000, "replay controls not rendered");
        save("overview.bmp", overviewControls);
        renderer.GetCamera().Update();
        const auto overviewCamera = renderer.GetCamera().GetPos();
        runtime.m_replayPlayer = firstPlayer->clientId;
        runtime.UpdateReplay(0);
        renderer.GetCamera().Update();
        const auto eye = renderer.GetCamera().GetPos();
        Require(std::abs(eye.x-firstPlayer->x) < .001f && std::abs(eye.z-firstPlayer->z) < .001f &&
            std::abs(eye.y-firstPlayer->y-PlayerPresentation::GetViewAndFireHeightOffset()) < .001f, "replay eye height or position differs from live camera");
        Require(std::abs(renderer.GetCamera().GetYawDegrees()-firstPlayer->yaw) < .001f &&
            std::abs(renderer.GetCamera().GetPitchDegrees()-firstPlayer->pitch) < .001f, "replay aim differs from recorded camera");
        const auto firstPerson = draw(true, true);
        Require(difference(overviewControls, firstPerson) > 100000, "replay camera switch unchanged");
        save("first-person.bmp", firstPerson);
        const float pausedTime = runtime.m_replayTime;
        runtime.UpdateReplay(2);
        Require(runtime.m_replayTime == pausedTime, "paused replay advanced");
        runtime.m_replayTime = 1;
        runtime.UpdateReplay(0);
        Require(runtime.m_replayTime == 1, "forward replay seek failed");
        runtime.m_replayTime = .5f;
        runtime.UpdateReplay(0);
        renderer.GetCamera().Update();
        Require(std::abs(renderer.GetCamera().GetPos().x-eye.x) < .001f, "backward replay seek failed");
        runtime.m_isReplayPlaying = true;
        runtime.UpdateReplay(.1f);
        Require(runtime.m_replayTime > .5f, "resumed replay did not advance");
        runtime.CloseReplay();
        Require(!runtime.m_replayWorld && !runtime.m_replay && !runtime.m_isReplayOpen, "return retained replay world");
        renderer.GetCamera().Update();
        const auto restored = renderer.GetCamera().GetPos();
        Require(std::abs(restored.x-originalCamera.x) < .001f && std::abs(restored.y-originalCamera.y) < .001f &&
            std::abs(restored.z-originalCamera.z) < .001f, "return changed original camera");
        std::cout << "PASS hidden replay GPU map, actors, Japanese controls, overview and first person; pause, seek, resume, return\n"
            << "actor_pixel_difference=" << actorDifference << " overview_eye=" << overviewCamera.x << ',' << overviewCamera.y << ',' << overviewCamera.z
            << " player_eye=" << eye.x << ',' << eye.y << ',' << eye.z << " eye_height=" << PlayerPresentation::GetViewAndFireHeightOffset() << '\n';
        runtime.m_preparedPlayerRenderer.reset();
        runtime.m_shotTraceEffects.Shutdown();
        gui.Shutdown();
        renderer.Shutdown();
        runtime.m_isHeadless = true;
    }

    static void ConnectionFailures()
    {
        NullTransport transport;
        ClientConnection connection(transport, NetworkProtocol::SERVER_CLIENT_ID, NetworkProtocol::PROTOCOL_VERSION);
        Require(connection.SetExpectedMapFingerprint(1), "expected fingerprint");
        connection.StartConnecting();
        HandshakeAck ack;
        ack.m_assignedClientId = 2;
        ack.m_assignedUserName = "test";
        ack.m_mapFingerprint = 2;
        ack.m_snapshotStreamId = 1;
        ByteWriter writer;
        Require(HandshakeSerializer::WriteAck(writer, ack), "ack encode");
        Require(!connection.HandlePacket(99, PACKET_TYPE::HANDSHAKE_ACK, writer.GetBuffer()), "wrong sender");
        Require(connection.GetState() == CLIENT_CONNECTION_STATE::CONNECTING, "wrong sender changed state");
        Require(!connection.HandlePacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::HANDSHAKE_ACK, writer.GetBuffer()), "mismatch accepted");
        Require(connection.GetConnectFailureReason() == CONNECT_FAILURE_REASON::MAP_MISMATCH, "typed mismatch missing");
        Require(connection.GetServerMapFingerprint() == 2, "fingerprint lost");
        connection.Update(std::chrono::seconds{ 30 });
        Require(connection.GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED, "mismatch retried");
        connection.StartConnecting();
        Require(connection.GetConnectFailureReason() == CONNECT_FAILURE_REASON::NONE, "old failure retained");
        connection.Update(std::chrono::seconds{ 10 });
        Require(connection.GetConnectFailureReason() == CONNECT_FAILURE_REASON::NO_RESPONSE, "timeout reason missing");
        Require(connection.GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED, "timeout still connecting");
        Require(std::string(ClientConnection::GetConnectFailureMessage(CONNECT_FAILURE_REASON::MAP_MISMATCH)).find("体格") != std::string::npos, "missing Japanese message");
        connection.StartConnecting();
        const std::vector<std::uint8_t> reject{1, 0, 26, 0, 0, 0, 0, 0, 0, 0, 2};
        connection.HandlePacket(99, PACKET_TYPE::REJECT, reject);
        Require(connection.GetState() == CLIENT_CONNECTION_STATE::CONNECTING, "foreign reject accepted");
        connection.HandlePacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::REJECT, reject);
        Require(connection.GetConnectFailureReason() == CONNECT_FAILURE_REASON::VERSION_MISMATCH, "reject reason missing");
        Require(connection.GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED, "reject did not stop retry");
        connection.StartConnecting();
        auto latencyReject = reject;
        latencyReject[0] = 4;
        connection.HandlePacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::REJECT, latencyReject);
        Require(connection.GetConnectFailureReason() == CONNECT_FAILURE_REASON::HIGH_LATENCY, "high latency reason missing");
        Require(connection.GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED, "high latency kept connecting");
        Require(std::string(ClientConnection::GetConnectFailureMessage(CONNECT_FAILURE_REASON::HIGH_LATENCY)).find("通信遅延") != std::string::npos,
            "high latency Japanese message missing");
        ClientRuntime runtime(std::make_unique<NullTransport>(), true, {}, {}, "Data/Maps/Default.hkmap");
        runtime.m_connection.emplace(transport, NetworkProtocol::SERVER_CLIENT_ID, NetworkProtocol::PROTOCOL_VERSION);
        runtime.m_connection->SetExpectedMapFingerprint(1);
        runtime.m_connection->StartConnecting();
        runtime.m_connection->HandlePacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::HANDSHAKE_ACK, writer.GetBuffer());
        runtime.EndFrontendSession();
        Require(runtime.GetLastConnectionDiagnostic() == "client=0000000000000001 server=0000000000000002", "diagnostic lost on lobby return");
        std::cout << "PASS connection mismatch, timeout, retry reset and source checks\n";
    }

    static void AdmissionProbe()
    {
        class ProbeTransport final : public INetworkTransport
        {
        public:
            std::vector<std::uint8_t> pong;
            std::size_t replyCount = 0;
            void Send(ClientId _destination, PACKET_TYPE _type, DELIVERY_MODE _mode,
                std::span<const std::uint8_t> _payload) override
            {
                if (_type != PACKET_TYPE::PONG)
                {
                    return;
                }
                Require(_destination == NetworkProtocol::SERVER_CLIENT_ID, "probe destination changed");
                Require(_mode == DELIVERY_MODE::UNRELIABLE, "probe sent reliably");
                pong.assign(_payload.begin(), _payload.end());
                ++replyCount;
            }
            void PollReceive(const ReceiveCallback&) override
            {
            }
            bool RegisterEndpoint(ClientId, const NetworkEndpoint&) override
            {
                return true;
            }
            bool UnregisterEndpoint(ClientId) override
            {
                return true;
            }
        };

        auto transport = std::make_unique<ProbeTransport>();
        auto* recorder = transport.get();
        ClientRuntime runtime(std::move(transport), true, {}, {}, "Data/Maps/Default.hkmap");
        runtime.m_connection.emplace(*recorder, NetworkProtocol::SERVER_CLIENT_ID, NetworkProtocol::PROTOCOL_VERSION);
        const std::vector<std::uint8_t> challenge{255, 254, 253, 252, 251, 250, 249, 248};
        runtime.HandleServerPacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::PING, challenge);
        Require(recorder->replyCount == 0, "disconnected client answered probe");
        runtime.m_connection->StartConnecting();
        runtime.HandleServerPacket(99, PACKET_TYPE::PING, challenge);
        runtime.HandleServerPacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::PING,
            std::span<const std::uint8_t>(challenge).first(7));
        Require(recorder->replyCount == 0, "foreign or malformed probe answered");
        runtime.HandleServerPacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::PING, challenge);
        Require(recorder->pong == challenge, "opaque probe bytes changed");
        Require(recorder->replyCount == 1, "probe reply missing");
        Require(runtime.m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTING, "probe established connection");
        HandshakeAck ack;
        ack.m_assignedClientId = 2;
        ack.m_assignedUserName = "probe";
        ack.m_snapshotStreamId = 1;
        ByteWriter writer;
        Require(HandshakeSerializer::WriteAck(writer, ack), "probe ack encoding");
        Require(runtime.m_connection->HandlePacket(NetworkProtocol::SERVER_CLIENT_ID,
            PACKET_TYPE::HANDSHAKE_ACK, writer.GetBuffer()), "probe connection did not complete");
        runtime.HandleServerPacket(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::PING, challenge);
        Require(recorder->replyCount == 1, "connected client answered admission probe");
        std::cout << "PASS admission probe runtime dispatch, source, length, state and opaque reply\n";
    }

    static void LiveSettings(std::uint16_t port, const std::string& url)
    {
        SnapshotApplier probe;
        probe.m_hasPlaybackTick = true;
        probe.m_playbackTick = 123.0;
        probe.SetRemoteInterpolationSettings(100, 4.0f);
        Require(!probe.m_isPlaybackResetRequested, "speed-only reset playback");
        Require(probe.m_playbackTick == 123.0, "speed-only moved playback");
        probe.SetRemoteInterpolationSettings(49, 4.0f);
        Require(probe.m_isPlaybackResetRequested, "delay change did not reset");
        probe.SetRemoteInterpolationSettings(49, 1.25f);
        Require(probe.m_isPlaybackResetRequested, "pending reset was lost");

        PlayerBodyDimensions body;
        Require(PlayerBodySettingsSerializer::Load("Data/Settings/PlayerBody.hksettings", body), "body load");
        Require(PlayerBody::Set(body), "body apply");
        std::vector<std::unique_ptr<ClientRuntime>> clients;
        for (const char* name : {"live-one", "live-two", "live-three"})
        {
            if (url.empty())
            {
                clients.push_back(CombatClient(port, name));
            }
            else
            {
                Require(url.starts_with("tcp://127.0.0.1:"), "local lobby only");
                std::unique_ptr<ClientRuntime> runtime = std::make_unique<ClientRuntime>(
                    nullptr, true, "", "", "Data/Maps/Default.hkmap");
                ConfigureLobby(*runtime, url, name);
                clients.push_back(std::move(runtime));
            }
        }
        bool joined = url.empty();
        int stage = 1;
        int timeoutSeconds = 70;
        if (std::getenv("HK_BATTLE_GUI_TEST") != nullptr)
        {
            timeoutSeconds = 180;
        }
        const std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
        while (std::chrono::steady_clock::now() < deadline)
        {
            bool lobbyReady = true;
            for (std::unique_ptr<ClientRuntime>& runtime : clients)
            {
                runtime->GetTimeSystem().Update();
                runtime->OnTick(runtime->GetTimeSystem().GetDeltaTime());
                if (!runtime->m_lobbyState.isConnected) { lobbyReady = false; }
            }
            if (!joined)
            {
                if (lobbyReady)
                {
                    for (std::unique_ptr<ClientRuntime>& runtime : clients) { runtime->JoinServer(); }
                    joined = true;
                }
            }
            bool all = true;
            for (std::unique_ptr<ClientRuntime>& runtime : clients)
            {
                if (runtime->m_lastRuntimeSettingsRevision != static_cast<std::uint32_t>(stage)) { all = false; }
                if (runtime->GetLocalPlayerSnapshot() == nullptr) { all = false; }
                if (runtime->GetGamePhase() != CLIENT_GAME_PHASE::PLAYING) { all = false; }
            }
            if (all)
            {
                if (stage == 1)
                {
                    std::cout << "LIVE_READY three connected runtimes" << std::endl;
                }
                else
                {
                    for (std::unique_ptr<ClientRuntime>& runtime : clients)
                    {
                        Require(runtime->GetConnection()->GetSnapshotIntervalTicks() == 6, "live interval");
                        Require(std::abs(runtime->m_snapshotApplier.m_remoteInterpolationDelaySeconds - 0.049f) < 0.00001f, "live delay");
                        float expected = 4.0f;
                        if (stage == 2)
                        {
                            expected = 1.25f;
                        }
                        Require(runtime->m_snapshotApplier.m_remoteCorrectionSpeed == expected, "live speed");
                    }
                    std::cout << "LIVE_APPLIED revision=" << stage << " clients=3" << std::endl;
                    if (stage == 3)
                    {
                        for (std::unique_ptr<ClientRuntime>& runtime : clients) { runtime->Shutdown(); }
                        std::cout << "PASS three real C++ runtimes dynamic settings and speed-only playback preservation" << std::endl;
                        return;
                    }
                }
                ++stage;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error("live settings timed out");
    }

    static void Settings(std::uint16_t port, const std::string& url)
    {
        PlayerBodyDimensions body;
        Require(PlayerBodySettingsSerializer::Load("Data/Settings/PlayerBody.hksettings", body), "body load");
        Require(PlayerBody::Set(body), "body apply");
        std::unique_ptr<ClientRuntime> first;
        std::unique_ptr<ClientRuntime> second;
        if (url.empty())
        {
            first = CombatClient(port, "settings-one");
            second = CombatClient(port, "settings-two");
        }
        else
        {
            Require(url.starts_with("tcp://127.0.0.1:"), "settings local lobby only");
            first = std::make_unique<ClientRuntime>(nullptr, true, "", "", "GoBattle/server/testdata/Combat.hkmap");
            second = std::make_unique<ClientRuntime>(nullptr, true, "", "", "GoBattle/server/testdata/Combat.hkmap");
            ConfigureLobby(*first, url, "settings-one");
            ConfigureLobby(*second, url, "settings-two");
            Await(*first, *second, [&]
            {
                if (!first->m_lobbyState.isConnected) { return false; }
                return second->m_lobbyState.isConnected;
            });
            first->JoinServer();
            second->JoinServer();
        }
        Await(*first, *second, [&]
        {
            for (auto* runtime : {first.get(), second.get()})
            {
                if (runtime->m_lastRuntimeSettingsRevision != 1) { return false; }
                if (runtime->GetLocalPlayerSnapshot() == nullptr) { return false; }
                if (runtime->GetGamePhase() != CLIENT_GAME_PHASE::PLAYING) { return false; }
            }
            return true;
        }, 25);
        // 設定受信だけで終わらず、開始後の入力を送り、サーバーの遅延診断まで通す。
        const auto inputStarted = std::chrono::steady_clock::now();
        Await(*first, *second, [&]
        {
            return std::chrono::steady_clock::now() - inputStarted >= std::chrono::seconds(1);
        });
        for (auto* runtime : {first.get(), second.get()})
        {
            Require(runtime->GetConnection()->GetSnapshotIntervalTicks() == 6, "snapshot interval not applied");
            Require(std::abs(runtime->m_snapshotApplier.m_remoteInterpolationDelaySeconds - 0.049f) < 0.00001f,
                "interpolation delay not applied to renderer");
            Require(runtime->m_snapshotApplier.m_remoteCorrectionSpeed == 1.25f,
                "correction speed not applied to renderer");
            runtime->Shutdown();
        }
        std::cout << "PASS two C++ runtimes: snapshot=6 interpolation=49ms correction=1.25; settings reached SnapshotApplier" << std::endl;
    }

    static void ConfigureLobby(ClientRuntime& runtime, const std::string& url, const char* name)
    {
        runtime.ConfigureFrontend([](const ClientSettings&)
        {
            return std::unique_ptr<INetworkTransport>{};
        }, {});
        runtime.ConfigureLobby(url, [](const std::string& host, std::uint16_t port)
            -> std::unique_ptr<INetworkTransport>
        {
            // 検証が外部サーバーへ接続しないことを、割当受信後にも確認する。
            if (host != "127.0.0.1")
            {
                return nullptr;
            }
            auto transport = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
            if (!transport->BindLoopback(0))
            {
                return nullptr;
            }
            if (!transport->Connect(NetworkProtocol::SERVER_CLIENT_ID, host, port))
            {
                return nullptr;
            }
            auto simulatedNetwork = std::make_unique<LossyTransport>(std::move(transport));
            return std::make_unique<ReliableTransport>(std::move(simulatedNetwork));
        });
        Require(runtime.SetUserName(name), "lobby name");
        Require(runtime.Initialize(), "lobby initialize");
        runtime.OpenLobby();
    }

    template<class Predicate>
    static void Await(ClientRuntime& first, ClientRuntime& second, Predicate condition, int seconds = 15)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < deadline)
        {
            for (auto* runtime : {&first, &second})
            {
                runtime->GetTimeSystem().Update();
                runtime->OnTick(runtime->GetTimeSystem().GetDeltaTime());
            }
            if (condition())
            {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        for (auto* runtime : {&first, &second})
        {
            std::cerr << "scene=" << static_cast<int>(runtime->GetScene())
                      << " phase=" << static_cast<int>(runtime->GetGamePhase())
                      << " lobby=" << static_cast<int>(runtime->m_lobbyState.phase)
                      << " status=" << runtime->m_frontendStatus << '\n';
        }
        throw std::runtime_error("Go lobby path timed out");
    }

    static void CheckNetworkRecovery(ClientRuntime& _first, ClientRuntime& _second)
    {
        using namespace std::chrono_literals;
        auto& reliable = dynamic_cast<ReliableTransport&>(_first.GetTransport());
        auto& network = dynamic_cast<LossyTransport&>(reliable.GetInner());
        const auto exercise = [&](std::chrono::milliseconds _rtt, float _sendLoss,
            std::chrono::milliseconds _duration)
        {
            network.SetRoundTripDelay(_rtt);
            network.SetDropRate(_sendLoss);
            const auto start = std::chrono::steady_clock::now();
            bool isStallObserved = false;
            Await(_first, _second, [&]
            {
                _first.m_moveX = -1.0f;
                if (_first.GetInputConfirmationState() == INPUT_CONFIRMATION_STATE::STALLED)
                {
                    isStallObserved = true;
                }
                return std::chrono::steady_clock::now() - start >= _duration;
            });
            Require(isStallObserved, "expected a gap in input confirmations");

            // 解除前と逆方向への移動をサーバーが反映するまで測り、遅延中の入力と区別する。
            const auto* before = _first.GetLocalPlayerSnapshot();
            Require(before != nullptr, "missing snapshot before restoring network");
            const auto beforeSequence = before->m_lastProcessedCommandSequence;
            const float beforeX = before->m_position.x;
            network.SetRoundTripDelay(0ms);
            network.SetDropRate(0.0f);
            const auto restored = std::chrono::steady_clock::now();
            Await(_first, _second, [&]
            {
                _first.m_moveX = 1.0f;
                if (_first.GetInputConfirmationState() != INPUT_CONFIRMATION_STATE::NORMAL)
                {
                    return false;
                }
                const auto* after = _first.GetLocalPlayerSnapshot();
                if (after == nullptr)
                {
                    return false;
                }
                if (after->m_lastProcessedCommandSequence <= beforeSequence)
                {
                    return false;
                }
                return after->m_position.x > beforeX + 0.25f;
            }, 5);
            _first.m_moveX = 0.0f;
            const auto elapsed = std::chrono::steady_clock::now() - restored;
            std::cout << "PASS recovery: added RTT=" << _rtt.count() << "ms send loss="
                << _sendLoss * 100.0f << "%; stall observed; acknowledged reverse movement="
                << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                << "ms after reset" << std::endl;
        };
        exercise(700ms, 0.0f, 1800ms);
        exercise(0ms, 1.0f, 800ms);
    }

    static void LobbyCombat(const std::string& url)
    {
        Require(url.starts_with("tcp://127.0.0.1:"), "local TCP lobby only");
        PlayerBodyDimensions body;
        Require(PlayerBodySettingsSerializer::Load("Data/Settings/PlayerBody.hksettings", body), "body load");
        Require(PlayerBody::Set(body), "body apply");
        ClientRuntime first(nullptr, true, {}, {}, "GoBattle/server/testdata/Combat.hkmap");
        ClientRuntime second(nullptr, true, {}, {}, "GoBattle/server/testdata/Combat.hkmap");
        ConfigureLobby(first, url, "lobby-shooter");
        ConfigureLobby(second, url, "lobby-target");
        const auto idle = [&]
        {
            for (auto* runtime : {&first, &second})
            {
                if (!runtime->m_lobbyState.isConnected) { return false; }
                if (runtime->m_lobbyState.phase != LobbyClient::Phase::Idle) { return false; }
            }
            return true;
        };
        const auto playing = [&]
        {
            for (auto* runtime : {&first, &second})
            {
                if (runtime->GetGamePhase() != CLIENT_GAME_PHASE::PLAYING) { return false; }
            }
            return true;
        };
        Await(first, second, idle);
        first.JoinServer();
        second.JoinServer();
        Await(first, second, playing, 25);
        const auto started = std::chrono::steady_clock::now();
        std::cout << "PASS C++ -> TCP GoLobby -> admitted UDP Go worker -> match started" << std::endl;

        bool damage = false;
        bool death = false;
        Await(first, second, [&]
        {
            const auto* target = second.GetLocalPlayerSnapshot();
            if (!target) { return false; }
            const auto* shooter = first.GetLocalPlayerSnapshot();
            if (!shooter)
            {
                return false;
            }
            // UDPの参加順でスポーン地点が入れ替わるため、実際の相手の位置へ照準を向ける。
            const float targetYaw = DirectX::XMConvertToDegrees(std::atan2(
                target->m_position.x - shooter->m_position.x,
                target->m_position.z - shooter->m_position.z));
            auto& camera = first.m_renderSystem.GetCamera();
            camera.Rotate(std::remainder(targetYaw - camera.GetYawDegrees(), 360.0f),
                -camera.GetPitchDegrees());
            first.m_isAttackRequested = !death;
            if (target->m_hp < 100) { damage = true; }
            if (target->m_lifeState == PLAYER_LIFE_STATE::DEAD) { death = true; }
            if (!death) { return false; }
            if (target->m_lifeState != PLAYER_LIFE_STATE::ALIVE) { return false; }
            return target->m_hp == 100;
        });
        first.m_isAttackRequested = false;
        Require(damage, "lobby damage missing");
        Require(first.GetLocalPlayerSnapshot()->m_killCount == 1, "lobby kill missing");
        std::cout << "PASS lobby combat: HP decreased, death, respawn, authoritative kill=1" << std::endl;

        const float initialX = first.GetLocalPlayerSnapshot()->m_position.x;
        // 実ウィンドウやマウスを操作せず、試合の通信から生成したImGuiの描画データを検査する。
        ImGui::CreateContext();
        ImGuiIO& graphIo = ImGui::GetIO();
        graphIo.IniFilename = nullptr;
        graphIo.DisplaySize = ImVec2(1280.0f, 720.0f);
        unsigned char* fontPixels = nullptr;
        int fontWidth = 0;
        int fontHeight = 0;
        graphIo.Fonts->GetTexDataAsRGBA32(&fontPixels, &fontWidth, &fontHeight);
        first.SetBuiltInDebugGuiVisible(false);
        first.m_clientDebugGui.ToggleNetworkGraphs();
        graphIo.AddMousePosEvent(1100.0f, 60.0f);
        const auto graphStart = std::chrono::steady_clock::now();
        first.m_moveX = 1;
        Await(first, second, [&]
        {
            ImGui::NewFrame();
            first.m_clientDebugGui.Render(first);
            ImGui::Render();
            Require(!graphIo.WantCaptureMouse, "graph captured mouse");
            Require(!graphIo.WantCaptureKeyboard, "graph captured keyboard");
            Require(first.m_inputMode == CLIENT_INPUT_MODE::GAMEPLAY, "graph blocked gameplay");
            // Runtime は固定更新後に入力を消すため、キー保持を毎フレーム再現する。
            first.m_moveX = 1;
            if (std::chrono::steady_clock::now() - graphStart < std::chrono::milliseconds(400))
            {
                return false;
            }
            Require(ImGui::GetDrawData()->TotalVtxCount > 100, "network graphs did not draw");
            const auto* player = first.GetLocalPlayerSnapshot();
            if (!player) { return false; }
            if (player->m_lastProcessedCommandSequence <= 5) { return false; }
            return player->m_position.x - initialX > 2;
        });
        first.m_moveX = 0;
        first.m_clientDebugGui.ToggleNetworkGraphs();
        ImGui::NewFrame();
        first.m_clientDebugGui.Render(first);
        ImGui::Render();
        Require(ImGui::GetDrawData()->TotalVtxCount == 0, "graph remained after toggle");
        ImGui::DestroyContext();
        std::cout << "PASS network graphs: visible during acknowledged movement; no mouse/keyboard capture; toggle off" << std::endl;
        std::cout << "PASS lobby movement: >2 units and acknowledged input Snapshot" << std::endl;
        CheckNetworkRecovery(first, second);

        // 製品の試合時間を短縮せず、実際の 5 分終了と RESET を待つ。
        auto nextProgress = started + std::chrono::seconds(30);
        Await(first, second, [&]
        {
            if (std::chrono::steady_clock::now() >= nextProgress)
            {
                std::cout << "WAIT real five-minute match; elapsed="
                          << std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now() - started).count() << "s" << std::endl;
                nextProgress += std::chrono::seconds(30);
            }
            for (auto* runtime : {&first, &second})
            {
                if (runtime->GetGamePhase() != CLIENT_GAME_PHASE::RESULTS) { return false; }
                if (!runtime->GetConnection()) { return false; }
                if (runtime->GetConnection()->GetState() != CLIENT_CONNECTION_STATE::DISCONNECTED) { return false; }
                Require(runtime->HasRetainedMatchResults(), "result lost after RESET");
            }
            return true;
        }, 320);
        Require(first.GetLocalPlayerSnapshot()->m_isMatchWinner, "winner result missing");
        Require(!second.GetLocalPlayerSnapshot()->m_isMatchWinner, "loser marked winner");
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started).count();
        std::cout << "PASS final Snapshot and retained results after RESET; elapsed=" << elapsed << "s" << std::endl;
        first.ReturnToLobby();
        second.ReturnToLobby();
        Await(first, second, idle);
        first.JoinServer();
        second.JoinServer();
        Await(first, second, playing, 25);
        std::cout << "PASS return to lobby and second match start" << std::endl;
        first.Shutdown();
        second.Shutdown();
    }

    static void Require(bool value, const char* message)
    {
        if (!value) { throw std::runtime_error(message); }
    }

    static std::unique_ptr<ClientRuntime> CombatClient(std::uint16_t port, const char* name)
    {
        auto udp = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
        Require(udp->BindLoopback(0), "combat loopback bind");
        Require(udp->Connect(NetworkProtocol::SERVER_CLIENT_ID, "127.0.0.1", port), "combat endpoint");
        auto runtime = std::make_unique<ClientRuntime>(std::make_unique<ReliableTransport>(std::move(udp)),
            true, "", "", "GoBattle/server/testdata/Combat.hkmap");
        Require(runtime->SetUserName(name), "combat name");
        Require(runtime->Initialize(), "combat initialize");
        return runtime;
    }

    static void Combat(std::uint16_t port)
    {
        PlayerBodyDimensions body;
        Require(PlayerBodySettingsSerializer::Load("Data/Settings/PlayerBody.hksettings", body), "body load");
        Require(PlayerBody::Set(body), "body apply");
        auto first = CombatClient(port, "shooter");
        auto second = CombatClient(port, "target");
        bool sawDamage = false;
        bool sawDeath = false;
        bool sawRespawn = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
        while (std::chrono::steady_clock::now() < deadline)
        {
            first->m_isAttackRequested = !sawDeath;
            for (auto* runtime : {first.get(), second.get()})
            {
                runtime->GetTimeSystem().Update();
                runtime->OnTick(runtime->GetTimeSystem().GetDeltaTime());
            }
            const auto* target = second->GetLocalPlayerSnapshot();
            if (target)
            {
                if (target->m_hp < 100) { sawDamage = true; }
                if (target->m_lifeState == PLAYER_LIFE_STATE::DEAD) { sawDeath = true; }
                if (sawDeath)
                {
                    if (target->m_lifeState == PLAYER_LIFE_STATE::ALIVE)
                    {
                        if (target->m_hp == 100) { sawRespawn = true; break; }
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Require(sawDamage, "C++ target did not receive damage snapshot");
        Require(sawDeath, "C++ target did not receive death snapshot");
        Require(sawRespawn, "C++ target did not receive respawn snapshot");
        const auto* shooter = first->GetLocalPlayerSnapshot();
        Require(shooter != nullptr, "shooter snapshot missing");
        Require(shooter->m_killCount == 1, "authoritative kill count missing");
        Require(shooter->m_currentAmmo < 30, "authoritative ammo unchanged");
        std::cout << "PASS two actual C++ clients -> Go combat: damage=1 death=1 respawn=1 kills="
                  << shooter->m_killCount << " ammo=" << shooter->m_currentAmmo << '\n';
        first->Shutdown();
        second->Shutdown();
    }

    /** @brief 仮想時刻で確認停滞の境界、同じ確認番号、再開時の履歴破棄を検証します。 */
    static void PredictionBoundaries()
    {
        using namespace std::chrono_literals;
        using State = INPUT_CONFIRMATION_STATE;
        const std::chrono::steady_clock::time_point start{};
        LocalPlayerPrediction prediction;
        GameObject player(1, nullptr);
        PlayerCommand command{};
        command.m_moveX = 1.0f;
        constexpr float step = 1.0f / 60;
        // 送信を止めず、入力生成の時刻だけを進めます。
        const auto send = [&](std::chrono::milliseconds elapsed, std::chrono::milliseconds interval = std::chrono::milliseconds{ 50 })
        {
            ++command.m_commandSequence;
            prediction.SubmitCommand(&player, command, step, nullptr, interval, start + elapsed);
        };
        send(0ms);
        send(149ms);
        Require(prediction.GetConfirmationState() == State::NORMAL, "early warning");
        send(150ms);
        Require(prediction.GetConfirmationState() == State::DELAYED, "warning missing");
        prediction.Reconcile(player, {}, {}, 0, step, nullptr, start + 250ms);
        send(299ms);
        Require(prediction.GetConfirmationState() == State::DELAYED, "duplicate ack reset timer");
        const auto before = player.GetTransform().m_position;
        send(300ms);
        send(450ms);
        Require(prediction.GetConfirmationState() == State::STALLED, "stop missing");
        Require((before - player.GetTransform().m_position).Length() == 0, "continued prediction");
        Require(prediction.GetPendingCommandCount() == 0, "stalled inputs retained");
        prediction.Reconcile(player, {}, {}, 0, step, nullptr, start + 460ms);
        Require(prediction.GetConfirmationState() == State::STALLED, "duplicate ack resumed prediction");
        prediction.Reconcile(player, {}, {}, 2, step, nullptr, start + 470ms);
        Require(prediction.GetConfirmationState() == State::NORMAL, "partial ack did not resume");
        Require(player.GetTransform().m_position.x == 0, "replayed outage on recovery");
        send(480ms);
        Require(std::abs(player.GetTransform().m_position.x - 5 * step) < 0.0001f, "new input missing");
        prediction.Reset();
        send(1000ms, 1000ms);
        send(2000ms, 1000ms);
        Require(prediction.GetConfirmationState() == State::NORMAL, "normal low rate flagged");
        prediction.PauseConfirmationTimer();
        Require(prediction.GetPendingCommandCount() == 2, "menu lost in-flight inputs");
        send(5000ms);
        Require(prediction.GetConfirmationState() == State::NORMAL, "menu counted as outage");
        prediction.Reset();
        ++command.m_commandSequence;
        prediction.SubmitCommand(&player, command, step, nullptr, 50ms, start, 400ms);
        send(440ms);
        Require(prediction.GetConfirmationState() == State::NORMAL, "early stop on high RTT");
        prediction.Reset();
        for (int i = 0; i < 181; ++i) send(3000ms);
        Require(prediction.GetConfirmationState() == State::STALLED, "history unbounded");
        prediction.Reset();
        Require(prediction.GetConfirmationState() == State::NORMAL, "reset retained warning");
        std::cout << "PASS 150/300 ms, duplicate ACK, partial recovery, slow snapshots, history cap, reset\n";
    }

    /** @brief 実UDPで上り全損と下り遅延を別々に発生させ、停止中の送信と復帰を確認します。 */
    static void PredictionOutage(ClientRuntime& runtime, LossyTransport& transport, bool upstream)
    {
        using namespace std::chrono_literals;
        using Clock = std::chrono::steady_clock;
        using State = INPUT_CONFIRMATION_STATE;
        const auto start = Clock::now();
        const auto received = runtime.GetConnection()->GetSnapshotReceivedCount();
        if (upstream) transport.SetDropRate(1.0f);
        else transport.SetReceiveDelay(800ms);
        std::chrono::milliseconds warning{}, stop{};
        std::uint32_t stoppedSequence = 0;
        Vector3 stoppedPosition{};
        // 継続入力を与えた状態で、通常の受信・固定更新・描画姿勢更新を通します。
        const auto tick = [&]()
        {
            runtime.GetTimeSystem().Update();
            runtime.m_moveX = 1.0f;
            runtime.OnTick(runtime.GetTimeSystem().GetDeltaTime());
            std::this_thread::sleep_for(3ms);
        };
        while (Clock::now() - start < 550ms)
        {
            tick();
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
            const auto state = runtime.GetInputConfirmationState();
            if (state == State::DELAYED && warning == 0ms) warning = elapsed;
            if (state != State::STALLED) continue;
            auto* object = runtime.GetWorld().FindObject(runtime.m_localPlayerObjectId);
            Require(object != nullptr, "lost player during stall");
            if (stop == 0ms)
            {
                stop = elapsed;
                stoppedSequence = runtime.m_commandSequence;
                stoppedPosition = object->GetRenderTransform().m_position;
            }
            Require((object->GetRenderTransform().m_position - stoppedPosition).Length() < 0.001f, "camera drift while stalled");
            Require(runtime.m_localPlayerPrediction.GetPendingCommandCount() == 0, "history grew during outage");
        }
        Require(warning > 0ms && stop > warning, "missing warning or stop");
        Require(runtime.m_commandSequence > stoppedSequence + 4, "input transmission stopped");
        const auto arrivals = runtime.GetConnection()->GetSnapshotReceivedCount() - received;
        if (upstream) Require(arrivals > 2, "upstream test also lost downstream");
        else Require(arrivals == 0, "downstream delay not applied");
        transport.SetDropRate(0.0f);
        transport.SetReceiveDelay(0ms);
        const auto restore = Clock::now();
        while (Clock::now() - restore < 1s && runtime.GetInputConfirmationState() != State::NORMAL) tick();
        Require(runtime.GetInputConfirmationState() == State::NORMAL, "confirmation did not resume");
        Require(runtime.GetLocalPlayerSnapshot()->m_lastProcessedCommandSequence > stoppedSequence, "no new ack");
        Require(runtime.m_localPlayerPrediction.GetPendingCommandCount() <= 2, "outage replayed");
        std::cout << "PASS " << (upstream ? "100% send loss" : "800ms receive delay")
                  << " warning=" << warning.count() << "ms stop=" << stop.count() << "ms snapshots=" << arrivals
                  << " recovered=" << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - restore).count() << "ms\n";
    }

    /** @brief ローカルGoBattle接続後の移動と、指定時は通信異常時の予測制限を確認します。 */
    static void Run(std::uint16_t port, bool testPrediction = false)
    {
        PlayerBodyDimensions body;
        Require(PlayerBodySettingsSerializer::Load("Data/Settings/PlayerBody.hksettings", body), "body load");
        Require(PlayerBody::Set(body), "body apply");
        auto udp = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
        Require(udp->BindLoopback(0), "loopback bind");
        Require(udp->Connect(NetworkProtocol::SERVER_CLIENT_ID, "127.0.0.1", port), "connect endpoint");
        auto reliable = std::make_unique<ReliableTransport>(std::move(udp));
        std::unique_ptr<INetworkTransport> network = std::move(reliable);
        LossyTransport* transport = nullptr;
        if (testPrediction)
        {
            auto lossy = std::make_unique<LossyTransport>(std::move(network));
            transport = lossy.get();
            network = std::move(lossy);
        }
        ClientRuntime runtime(std::move(network), true, {}, {}, "Data/Maps/Default.hkmap");
        Require(runtime.SetUserName("go-compatibility"), "name");
        Require(runtime.Initialize(), "initialize");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        bool hasStart = false;
        float startX = 0;
        float maximumTravel = 0;
        std::uint32_t lastSequence = 0;
        bool grounded = false;
        while (std::chrono::steady_clock::now() < deadline)
        {
            runtime.GetTimeSystem().Update();
            runtime.m_moveX = 1.0f;
            runtime.OnTick(runtime.GetTimeSystem().GetDeltaTime());
            const auto* snapshot = runtime.GetLocalPlayerSnapshot();
            if (snapshot)
            {
                if (!hasStart) { startX = snapshot->m_position.x; hasStart = true; }
                maximumTravel = std::max(maximumTravel, std::abs(snapshot->m_position.x - startX));
                lastSequence = snapshot->m_lastProcessedCommandSequence;
                grounded = snapshot->m_isGrounded;
                if (maximumTravel > 2.0f)
                {
                    if (lastSequence > 5)
                    {
                        if (runtime.m_lastRuntimeSettingsRevision == 1) { break; }
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Require(runtime.GetConnection() != nullptr, "connection absent");
        Require(runtime.GetConnection()->GetState() == CLIENT_CONNECTION_STATE::CONNECTED, "not connected");
        Require(runtime.m_lastRuntimeSettingsRevision == 1, "reliable settings not received");
        Require(hasStart, "snapshot not received");
        Require(lastSequence > 5, "input not acknowledged in snapshot");
        Require(maximumTravel > 2.0f, "authoritative movement absent");
        Require(grounded, "map grounding absent");
        std::cout << "PASS actual C++ ClientRuntime -> Go UDP -> movement -> Snapshot: travel="
                  << maximumTravel << " sequence=" << lastSequence << " settings=1 grounded=1\n";
        if (testPrediction)
        {
            PredictionOutage(runtime, *transport, true);
            PredictionOutage(runtime, *transport, false);
        }
        runtime.Shutdown();
    }
};

int main(int argc, char** argv)
{
    try
    {
        ClientRuntimeLobbyTest::Require(argc >= 2, "usage: GoBattleClient PORT [combat]");
        if (std::string(argv[1]) == "--lobby-profile-names")
        {
            ClientRuntimeLobbyTest::Require(argc == 3, "usage: --lobby-profile-names FRESH_PROFILE_PATH");
            ClientRuntimeLobbyTest::LobbyProfileNames(argv[2]);
            return 0;
        }
        if (std::string(argv[1]) == "--prediction")
        {
            ClientRuntimeLobbyTest::PredictionBoundaries();
            if (argc == 3) ClientRuntimeLobbyTest::Run(static_cast<std::uint16_t>(std::stoi(argv[2])), true);
            return 0;
        }
        if (std::string(argv[1]) == "--map-cache") { RunMapDownloadCacheTests();return 0; }
        if (std::string(argv[1]) == "--replay-gpu")
        {
            ClientRuntimeLobbyTest::Require(argc == 4, "usage: --replay-gpu FILE MATCH_ID");
            ClientRuntimeLobbyTest::ReplayGpu(argv[2], argv[3]);
            return 0;
        }
        if (std::string(argv[1]) == "--connection-failures")
        {
            ClientRuntimeLobbyTest::ConnectionFailures();
            ClientRuntimeLobbyTest::AdmissionProbe();
            return 0;
        }
        if (std::string(argv[1]) == "--live-settings")
        {
            ClientRuntimeLobbyTest::Require(argc == 3, "usage: --live-settings PORT|tcp://127.0.0.1:PORT");
            const std::string endpoint = argv[2];
            if (endpoint.starts_with("tcp://"))
            {
                ClientRuntimeLobbyTest::LiveSettings(0, endpoint);
            }
            else
            {
                ClientRuntimeLobbyTest::LiveSettings(static_cast<std::uint16_t>(std::stoi(endpoint)), "");
            }
            return 0;
        }
        if (std::string(argv[1]) == "--trace-gpu")
        {
            TestShotTraceGpu();
            return 0;
        }
        if (std::string(argv[1]) == "--trace-visuals")
        {
            TestShotTraceVisuals();
            return 0;
        }
        if (std::string(argv[1]) == "--lobby-settings")
        {
            ClientRuntimeLobbyTest::Require(argc == 3, "usage: GoBattleClient --lobby-settings tcp://127.0.0.1:PORT");
            ClientRuntimeLobbyTest::Settings(0, argv[2]);
            return 0;
        }
        if (std::string(argv[1]) == "--settings")
        {
            ClientRuntimeLobbyTest::Require(argc == 3, "usage: GoBattleClient --settings PORT");
            ClientRuntimeLobbyTest::Settings(static_cast<std::uint16_t>(std::stoi(argv[2])), "");
            return 0;
        }
        if (std::string(argv[1]) == "--lobby")
        {
            ClientRuntimeLobbyTest::Require(argc == 3, "usage: GoBattleClient --lobby tcp://127.0.0.1:PORT");
            ClientRuntimeLobbyTest::LobbyCombat(argv[2]);
            return 0;
        }
        const auto port = static_cast<std::uint16_t>(std::stoi(argv[1]));
        if (argc == 3) { ClientRuntimeLobbyTest::Combat(port); }
        else { ClientRuntimeLobbyTest::Run(port); }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
