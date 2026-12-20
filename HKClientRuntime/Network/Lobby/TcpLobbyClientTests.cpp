#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include "LobbyClient.h"
#include "LobbyProtocol.h"
#include "ReplayTransfer.h"
#include "ReplayHistory.h"
#include "../../../HKGameShared/Network/MatchStatus.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <fstream>
#include <iomanip>

using namespace LobbyProtocol;
namespace
{
    int checks = 0;
    void Check(bool _value)
    {
        ++checks;
        if (!_value)
        {
            std::cerr << "TCP client check failed: " << checks << '\n';
            std::exit(1);
        }
    }
    template <class Predicate> void Await(LobbyClient& _client, Predicate _predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (_predicate(_client.Snapshot()))
            {
                Check(true);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::cerr << "last diagnostic: phase=" << static_cast<int>(_client.Snapshot().phase) << " complete=" << _client.Snapshot().completedCommand << " " << _client.Snapshot().message << '\n';
        Check(false);
    }
    class Server final
    {
    public:
        Server()
        {
            listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            Check(listener != INVALID_SOCKET);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Check(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
            int length = sizeof(address);
            Check(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0);
            port = ntohs(address.sin_port);
            Check(listen(listener, 4) == 0);
            worker = std::thread(
                [this]
                {
                    Run();
                });
        }
        ~Server()
        {
            isStopped = true;
            worker.join();
            closesocket(listener);
        }
        std::uint16_t port = 0;
        std::atomic<bool> isReserved = false, isSilent = false, isMalformed = false;
        std::atomic<bool> isChatAckDropped = false, isChatRejected = false, isChatSaveFailing = false;
        std::atomic<int> chatRequests = 0, chatCommits = 0;
        std::atomic<int> joins = 0, pongs = 0, readyRequests = 0, failures = 0, transfers = 0;
        std::atomic<int> readyMode = 0;
        std::atomic<bool> isReplayRejected = false, isReplayCorrupt = false, isReplayBadOffset = false;
        std::atomic<int> replayChunks = 0;
        const std::string replayBytes = std::string(90000, 'r');

    private:
        void Send(SOCKET _client, const ByteWriter& _body, bool _isSplit = false)
        {
            const auto bytes = Frame(_body);
            std::size_t offset = 0;
            while (offset < bytes.size())
            {
                int sendLength = 1;
                if (!_isSplit)
                {
                    sendLength = static_cast<int>(bytes.size() - offset);
                }
                const int count = send(_client, reinterpret_cast<const char*>(bytes.data() + offset),
                                       sendLength, 0);
                if (count <= 0)
                {
                    return;
                }
                offset += count;
            }
        }
        void Run()
        {
            SOCKET client = INVALID_SOCKET;
            FrameDecoder decoder;
            const std::string assignment = "assigned 127.0.0.1 54000 0123456789abcdef0123456789abcdef match1";
            std::string phase = "idle", name;
            std::string committedChatId;
            while (!isStopped)
            {
                fd_set readers;
                FD_ZERO(&readers);
                SOCKET readSocket = client;
                if (client == INVALID_SOCKET)
                {
                    readSocket = listener;
                }
                FD_SET(readSocket, &readers);
                timeval delay{0, 10000};
                if (select(0, &readers, nullptr, nullptr, &delay) != 1)
                {
                    continue;
                }
                if (client == INVALID_SOCKET)
                {
                    client = accept(listener, nullptr, nullptr);
                    decoder.Reset();
                    phase = "idle";
                    continue;
                }
                std::uint8_t bytes[4096];
                const int count = recv(client, reinterpret_cast<char*>(bytes), sizeof(bytes), 0);
                if (count <= 0)
                {
                    closesocket(client);
                    client = INVALID_SOCKET;
                    continue;
                }
                if (isSilent)
                {
                    continue;
                }
                if (isMalformed)
                {
                    const char oversized[] = {0x7f, 0, 0, 0};
                    send(client, oversized, 4, 0);
                    continue;
                }
                const auto snapshot = [&](std::uint32_t _request)
                {
                    auto body = MakeMessage(MESSAGE::SNAPSHOT, _request);
                    WriteString(body, std::to_string(joins.load()));
                    WriteString(body, name);
                    body.WriteUInt32(3);
                    std::uint32_t readyCount = 0;
                    if (phase == "queued")
                    {
                        readyCount = 1;
                    }
                    body.WriteUInt32(readyCount);
                    WriteString(body, phase);
                    WriteString(body, "");
                    Send(client, body, true);
                };
                decoder.Feed({bytes, static_cast<std::size_t>(count)},
                             [&](std::span<const std::uint8_t> _body)
                             {
                                 ByteReader reader(_body);
                                 std::uint8_t type;
                                 std::uint32_t request;
                                 reader.ReadUInt8(type);
                                 reader.ReadUInt32(request);
                                 switch (static_cast<MESSAGE>(type))
                                 {
                                 case MESSAGE::REPLAY_MANIFEST_REQUEST:
                                 {
                                     std::string matchId, token;
                                     if (!ReadString(reader, matchId, 64) || !ReadString(reader, token, 32) ||
                                         matchId != "replay-match" || token != std::string(32, 'a'))
                                     {
                                         return false;
                                     }
                                     if (isReplayRejected)
                                     {
                                         auto error = MakeMessage(MESSAGE::REPLAY_ERROR, request);
                                         WriteString(error, "Replay no longer available");
                                         Send(client, error);
                                         break;
                                     }
                                     auto manifest = MakeMessage(MESSAGE::REPLAY_MANIFEST, request);
                                     WriteString(manifest, matchId);
                                     WriteString(manifest, isReplayCorrupt ? std::string(64, '0') : MapDownloadCache::Hash(replayBytes));
                                     manifest.WriteUInt32(static_cast<std::uint32_t>(replayBytes.size()));
                                     Send(client, manifest);
                                     break;
                                 }
                                 case MESSAGE::REPLAY_CHUNK_REQUEST:
                                 {
                                     std::string matchId, token;
                                     std::uint32_t offset = 0;
                                     if (!ReadString(reader, matchId, 64) || !ReadString(reader, token, 32) ||
                                         !reader.ReadUInt32(offset) || matchId != "replay-match" ||
                                         token != std::string(32, 'a') || offset >= replayBytes.size() ||
                                         offset % ReplayTransfer::CHUNK_BYTES != 0)
                                     {
                                         return false;
                                     }
                                     ++replayChunks;
                                     auto chunk = MakeMessage(MESSAGE::REPLAY_CHUNK, request);
                                     WriteString(chunk, matchId);
                                     chunk.WriteUInt32(offset + (isReplayBadOffset ? 1 : 0));
                                     const auto size = (std::min)(std::size_t(ReplayTransfer::CHUNK_BYTES), replayBytes.size() - offset);
                                     chunk.WriteBytes({reinterpret_cast<const std::uint8_t*>(replayBytes.data() + offset), size});
                                     Send(client, chunk);
                                     break;
                                 }
                                 case MESSAGE::JOIN:
                                 {
                                     ReadString(reader, name, 48);
                                     ++joins;
                                     snapshot(request);
                                     auto ping = MakeMessage(MESSAGE::PING, 0);
                                     ping.WriteUInt32(42);
                                     Send(client, ping);
                                     break;
                                 }
                                 case MESSAGE::PONG:
                                 {
                                     std::uint32_t sequence;
                                     reader.ReadUInt32(sequence);
                                     if (sequence != 42)
                                     {
                                         return false;
                                     }
                                     ++pongs;
                                     auto latency = MakeMessage(MESSAGE::LATENCY, 0);
                                     latency.WriteUInt32(49);
                                     Send(client, latency);
                                     break;
                                 }
                                 case MESSAGE::READY_MODE:
                                 case MESSAGE::SET_READY:
                                 {
                                     ++readyRequests;
                                     std::uint8_t ready;
                                     reader.ReadUInt8(ready);
                                     if (static_cast<MESSAGE>(type) == MESSAGE::READY_MODE)
                                     {
                                         if (ready < 1 || ready > 5 || reader.GetRemainingSize() != 0) return false;
                                         readyMode = ready;
                                     }
                                     else
                                     {
                                         readyMode = 0;
                                     }
                                     const bool isAccepted = !(isReserved && ready == 0);
                                     if (isAccepted)
                                     {
                                         if (ready)
                                         {
                                             phase = "queued";
                                         }
                                         else
                                         {
                                             phase = "idle";
                                         }
                                     }
                                     if (isReserved)
                                     {
                                         phase = assignment;
                                     }
                                     auto result = MakeMessage(MESSAGE::READY_RESULT, request);
                                     result.WriteUInt8(isAccepted);
                                     WriteString(result, phase);
                                     const char* readyMessage = "";
                                     if (!isAccepted)
                                     {
                                         readyMessage = "Match reserved";
                                     }
                                     WriteString(result, readyMessage);
                                     Send(client, result);
                                     snapshot(0);
                                     if (isReserved)
                                     {
                                         auto match = MakeMessage(MESSAGE::MATCH_FOUND, 0);
                                         WriteString(match, assignment);
                                         Send(client, match);
                                     }
                                     break;
                                 }
                                 case MESSAGE::CHAT_SEND:
                                 {
                                     std::string messageId, text;
                                     ReadString(reader, messageId, 32);
                                     ReadString(reader, text, CHAT_MAX_BYTES);
                                     ++chatRequests;
                                     if (isChatRejected.exchange(false))
                                     {
                                         auto rejected = MakeMessage(MESSAGE::CHAT_REJECTED, request);
                                         WriteString(rejected, messageId);
                                         WriteString(rejected, "Chat rate limit exceeded.");
                                         Send(client, rejected);
                                         break;
                                     }
                                     if (isChatSaveFailing)
                                     {
                                         auto error = MakeMessage(MESSAGE::ERROR_MESSAGE, request);
                                         WriteString(error, "Chat save failed.");
                                         Send(client, error);
                                         break;
                                     }
                                     if (committedChatId != messageId)
                                     {
                                         // Model one durable commit; a retry must reuse the same message ID.
                                         committedChatId = messageId;
                                         ++chatCommits;
                                         auto chat = MakeMessage(MESSAGE::CHAT_MESSAGE, 0);
                                         chat.WriteUInt32(1792180800);
                                         WriteString(chat, name);
                                         WriteString(chat, text);
                                         Send(client, chat);
                                     }
                                     if (isChatAckDropped.exchange(false))
                                     {
                                         // Drop the ACK after commit to exercise the uncertain-send path.
                                         break;
                                     }
                                     auto acknowledgement = MakeMessage(MESSAGE::CHAT_ACK, request);
                                     WriteString(acknowledgement, messageId);
                                     Send(client, acknowledgement);
                                     break;
                                 }
                                 case MESSAGE::MAP_MANIFEST_REQUEST:
                                 {
                                     // 従来ロビー状態の試験では配信不可を明示し、接続自体は維持します。
                                     auto error = MakeMessage(MESSAGE::MAP_ERROR, request);
                                     WriteString(error, "Synthetic map unavailable");
                                     Send(client, error);
                                     break;
                                 }
                                 case MESSAGE::BATTLE_JOIN_FAILED:
                                     ++failures;
                                     phase = "idle";
                                     snapshot(request);
                                     break;
                                 case MESSAGE::BATTLE_JOIN_SUCCEEDED:
                                     ++transfers;
                                     snapshot(request);
                                     break;
                                 default:
                                     return false;
                                 }
                                 return true;
                             });
            }
            if (client != INVALID_SOCKET)
            {
                closesocket(client);
            }
        }
        SOCKET listener = INVALID_SOCKET;
        std::atomic<bool> isStopped = false;
        std::thread worker;
    };
} // namespace

// 分割された本文・不正名簿を拒否し、失敗時に表示値を変更しないことを検証します。
void TestMatchStatus()
{
    ByteWriter writer;
    writer.WriteUInt32(0x12345678);
    writer.WriteUInt32(42);
    writer.WriteUInt32(600);
    writer.WriteUInt8(1);
    writer.WriteUInt8(1);
    writer.WriteUInt16(3);
    writer.WriteUInt16(2);
    writer.WriteUInt8(2);
    writer.WriteUInt16(0);
    writer.WriteUInt8(2);
    writer.WriteUInt32(7);
    writer.WriteUInt8(1);
    writer.WriteUInt16(3);
    writer.WriteUInt16(2);
    writer.WriteUInt32(8);
    writer.WriteUInt8(2);
    writer.WriteUInt16(2);
    writer.WriteUInt16(3);
    writer.WriteUInt32(0);
    auto bytes = writer.GetBuffer();
    MatchStatus status;
    Check(MatchStatus::Read(bytes, status));
    Check(status.streamId == 0x123456780000002aULL && status.tick == 600 && status.GetTeam(8) == 2);
    Check(status.members[0].kills == 3 && status.members[1].deaths == 3);
    for (std::size_t size = 0; size < bytes.size(); ++size)
        Check(!MatchStatus::Read(std::span<const std::uint8_t>(bytes.data(), size), status));
    Check(status.tick == 600);
    bytes[bytes.size() - 9] = 1;
    Check(!MatchStatus::Read(bytes, status));
    bytes[bytes.size() - 9] = 2;
    bytes[bytes.size() - 10] = 7;
    Check(!MatchStatus::Read(bytes, status));
    ByteWriter battle;
    battle.WriteUInt32(0x12345678);
    battle.WriteUInt32(42);
    battle.WriteUInt32(900);
    battle.WriteUInt8(5);
    battle.WriteUInt8(0);
    battle.WriteUInt16(0);
    battle.WriteUInt16(0);
    battle.WriteUInt8(100);
    battle.WriteUInt16(2050);
    battle.WriteUInt8(0);
    const auto centerOffset = battle.GetBuffer().size();
    battle.WriteUInt16(static_cast<std::uint16_t>(-1235));
    battle.WriteUInt16(35);
    battle.WriteUInt16(730);
    battle.WriteUInt32(174);
    battle.WriteUInt16(2);
    battle.WriteUInt32(8);
    Check(MatchStatus::Read(battle.GetBuffer(), status));
    Check(status.mode == 5 && status.radiusDecimeters == 2050 && status.aliveCount == 100);
    Check(status.personalDamage == 174 && status.personalKills == 2 && status.spectatorTarget == 8);
    Check(status.ringCenterMeters == std::array<float, 3>{-123.5f, 3.5f, 73.0f});
    for (auto size = centerOffset; size < battle.GetBuffer().size(); ++size)
        Check(!MatchStatus::Read(std::span(battle.GetBuffer()).first(size), status));
    auto extra = battle.GetBuffer();
    extra.push_back(0);
    Check(!MatchStatus::Read(extra, status));
}

int main(int _argc, char** _argv)
{
    TestMatchStatus();
    WSADATA data{};
    Check(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    // 実機ではReadyを送らず、TLSロビーへの参加と退出だけを確認します。
    if (_argc == 4 && std::string(_argv[1]) == "--lan-probe")
    {
        LobbyClient::TcpSettings settings;
        settings.lanHost = _argv[2];
        LobbyClient client(_argv[3], settings);
        client.Submit(LobbyClient::Command::Open, "LAN connection check");
        Await(client, [](const auto& _state) { return _state.isConnected; });
        Check(!client.Snapshot().playerId.empty());
        client.Submit(LobbyClient::Command::Leave);
        Await(client, [](const auto& _state) { return _state.phase == LobbyClient::Phase::Closed; });
        std::cout << "PASS LAN TLS lobby join/leave (no Ready, no match allocation)\n";
        WSACleanup();
        return 0;
    }
    if (_argc == 2)
    {
        LobbyClient first(_argv[1]), second(_argv[1]), observer(_argv[1]);
        first.Submit(LobbyClient::Command::Open, "先頭");
        second.Submit(LobbyClient::Command::Open, "二番");
        observer.Submit(LobbyClient::Command::Open, "観戦");
        for (auto* client : {&first, &second, &observer})
        {
            Await(*client,
                  [](const auto& _s)
                  {
                      return _s.isConnected && _s.participantCount == 3 && _s.isLatencyKnown;
                  });
        }
        first.Submit(LobbyClient::Command::Chat, "TCPチャット確認");
        for (auto* client : {&first, &second, &observer})
        {
            Await(*client,
                  [](const auto& _s)
                  {
                      return !_s.chatMessages.empty() && _s.chatMessages.back().text == "TCPチャット確認";
                  });
        }
        auto id = first.Submit(LobbyClient::Command::Ready);
        Await(first,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.phase == LobbyClient::Phase::Queued && _s.readyCount == 1;
              });
        id = first.Submit(LobbyClient::Command::Ready);
        Await(first,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.readyCount == 1;
              });
        id = first.Submit(LobbyClient::Command::Cancel);
        Await(first,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.phase == LobbyClient::Phase::Idle;
              });
        first.Submit(LobbyClient::Command::Ready);
        second.Submit(LobbyClient::Command::Ready);
        for (auto* client : {&first, &second})
        {
            Await(*client,
                  [](const auto& _s)
                  {
                      return _s.phase == LobbyClient::Phase::Assigned;
                  });
        }
        Check(observer.Snapshot().phase == LobbyClient::Phase::Idle && observer.Snapshot().matchId.empty());
        const auto assignment = first.Snapshot();
        Check(assignment.matchId == second.Snapshot().matchId);
        id = first.Submit(LobbyClient::Command::Cancel);
        Await(first,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id;
              });
        Check(first.Snapshot().phase == LobbyClient::Phase::Assigned);
        id = first.Submit(LobbyClient::Command::BattleFailed, assignment.matchId);
        Await(first,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.phase == LobbyClient::Phase::Idle;
              });
        Check(first.Snapshot().isConnected && !first.Snapshot().message.empty());
        second.Submit(LobbyClient::Command::BattleFailed, assignment.matchId);
        Await(second,
              [](const auto& _s)
              {
                  return _s.phase == LobbyClient::Phase::Idle;
              });
        observer.Submit(LobbyClient::Command::Leave);
        Await(first,
              [](const auto& _s)
              {
                  return _s.participantCount == 2;
              });
        observer.Submit(LobbyClient::Command::Open, "新規参加");
        Await(observer,
              [](const auto& _s)
              {
                  return _s.isConnected && _s.phase == LobbyClient::Phase::Idle && _s.chatMessages.empty();
              });
        std::cout << "PASS C++ LobbyClient <-> Go TCP <-> C++ battle allocation: " << checks << " checks\n";
        return 0;
    }
    {
        Server server;
        LobbyClient::TcpSettings settings;
        settings.commandTimeoutMilliseconds = 150;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port), settings);
        client.Submit(LobbyClient::Command::Open, "ack-loss");
        Await(client, [](const auto& _state) { return _state.isConnected; });

        server.isChatAckDropped = true;
        Check(client.Submit(LobbyClient::Command::Chat, "persist once") != 0);
        Check(client.Submit(LobbyClient::Command::Chat, "duplicate click") == 0);
        Await(client, [](const auto& _state) { return _state.phase == LobbyClient::Phase::Failed; });
        Check(server.chatCommits == 1);

        client.Submit(LobbyClient::Command::Open, "ack-loss");
        Await(client, [](const auto& _state)
        {
            if (!_state.isConnected)
            {
                // Reconnection must finish before checking its acknowledgement state.
                return false;
            }
            return !_state.isChatPending;
        });
        Check(server.chatRequests == 2);
        Check(server.chatCommits == 1);
        Check(client.Snapshot().chatMessages.empty());
    }
    {
        // 未保存と確定した拒否では接続を維持し、本文を入力欄へ戻せるようにする。
        Server server;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port));
        client.Submit(LobbyClient::Command::Open, "rejected");
        Await(client, [](const auto& _state) { return _state.isConnected; });

        server.isChatRejected = true;
        Check(client.Submit(LobbyClient::Command::Chat, "too fast") != 0);
        Await(client, [](const auto& _state) { return _state.chatRejectionCount == 1 && !_state.isChatPending; });
        const auto rejected = client.Snapshot();
        Check(rejected.isConnected && rejected.phase != LobbyClient::Phase::Failed);
        Check(rejected.rejectedChatText == "too fast" && rejected.message == "Chat rate limit exceeded.");
        Check(server.joins == 1 && server.chatCommits == 0);

        // 同じ接続で次の投稿を送れる。
        Check(client.Submit(LobbyClient::Command::Chat, "after limit") != 0);
        Await(client, [](const auto& _state) { return _state.chatMessages.size() == 1 && !_state.isChatPending; });
        Check(server.joins == 1 && server.chatCommits == 1);
    }
    {
        // 再接続後の再送も失敗したら投稿を諦め、ロビーへ留まれるようにする。
        Server server;
        LobbyClient::TcpSettings settings;
        settings.commandTimeoutMilliseconds = 150;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port), settings);
        client.Submit(LobbyClient::Command::Open, "save-failure");
        Await(client, [](const auto& _state) { return _state.isConnected; });

        server.isChatAckDropped = true;
        Check(client.Submit(LobbyClient::Command::Chat, "uncertain") != 0);
        Await(client, [](const auto& _state) { return _state.phase == LobbyClient::Phase::Failed; });
        Check(client.Snapshot().isChatPending);

        server.isChatSaveFailing = true;
        client.Submit(LobbyClient::Command::Open, "save-failure");
        Await(client, [](const auto& _state) { return _state.isConnected && !_state.isChatPending; });
        const auto abandoned = client.Snapshot();
        Check(abandoned.phase != LobbyClient::Phase::Failed && abandoned.chatRejectionCount == 1);
        Check(abandoned.rejectedChatText == "uncertain" && server.chatRequests == 2 && server.joins == 2);
    }
    for (const auto* endpoint : {"tcp://127.0.0.1:8081", "tcp://[::1]:8081", "tcp://localhost:1"})
    {
        Check(LobbyClient::IsAllowedUrl(endpoint));
    }
    for (const auto* endpoint :
         {"tcp://a:0", "tcp://a:65536", "tcp://a:1/x", "tcp://user@a:1", "tcp://::1:5", "tcp://:1"})
    {
        Check(!LobbyClient::IsAllowedUrl(endpoint));
    }
    Check(IsChatValid("日本語 test"));
    Check(IsChatValid(std::string(512, 'a')));
    for (const auto& text : {std::string(), std::string("   "), std::string("　"), std::string("\xc0\x80"),
                             std::string("a\nb"), std::string(513, 'a')})
    {
        Check(!IsChatValid(text));
    }
    auto body = MakeMessage(MESSAGE::PING, 0);
    body.WriteUInt32(42);
    const auto frame = Frame(body);
    for (std::size_t cut = 0; cut <= frame.size(); ++cut)
    {
        FrameDecoder decoder;
        int consumed = 0;
        auto consume = [&](std::span<const std::uint8_t> _data)
        {
            ++consumed;
            return _data.size() == 9;
        };
        Check(decoder.Feed(std::span(frame).first(cut), consume));
        Check(decoder.Feed(std::span(frame).subspan(cut), consume));
        Check(consumed == 1);
    }
    {
        FrameDecoder decoder;
        int consumed = 0;
        auto joined = frame;
        joined.insert(joined.end(), frame.begin(), frame.end());
        Check(decoder.Feed(joined,
                           [&](auto)
                           {
                               ++consumed;
                               return true;
                           }));
        Check(consumed == 2);
        const std::uint8_t invalid[] = {0, 1, 0, 1};
        Check(!decoder.Feed(invalid,
                            [](auto)
                            {
                                return true;
                            }));
    }
    {
        // 64KiB未満の大きな断片、資格の再送、ハッシュ検証、一時ファイル寿命を確認します。
        Server server;
        std::string temporaryPath;
        {
            LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port));
            client.Submit(LobbyClient::Command::Open, "replay viewer");
            Await(client, [](const auto& state) { return state.isConnected; });
            const auto payload = "replay-match " + std::string(32, 'a');
            client.Submit(LobbyClient::Command::ReplayManifest, payload);
            Await(client, [](const auto& state) { return state.isReplayReady; });
            auto state = client.Snapshot();
            Check(state.replayReceivedBytes == 90000 && state.replayTotalBytes == 90000 && server.replayChunks == 2);
            temporaryPath = state.replayPath;
            std::ifstream input(temporaryPath, std::ios::binary);
            const std::string downloaded((std::istreambuf_iterator<char>(input)), {});
            Check(downloaded == server.replayBytes);
            input.close();

            server.isReplayRejected = true;
            client.Submit(LobbyClient::Command::ReplayManifest, payload);
            Await(client, [](const auto& state) { return state.isReplayDownloadFailed; });
            Check(client.Snapshot().isConnected && !std::filesystem::exists(temporaryPath));

            server.isReplayRejected = false;
            server.isReplayCorrupt = true;
            const auto corruptRequest = client.Submit(LobbyClient::Command::ReplayManifest, payload);
            Await(client, [&](const auto& state)
            {
                return state.completedCommand >= corruptRequest && state.isReplayDownloadFailed &&
                    state.replayReceivedBytes == 90000;
            });
            Check(client.Snapshot().replayPath.empty() && client.Snapshot().isConnected);

            server.isReplayCorrupt = false;
            client.Submit(LobbyClient::Command::ReplayManifest, payload);
            Await(client, [](const auto& state) { return state.isReplayReady; });
            temporaryPath = client.Snapshot().replayPath;
        }
        Check(!std::filesystem::exists(temporaryPath));
    }
    {
        // オフセットがずれた断片はファイルへ確定せず、破損した接続を終了します。
        Server server;
        server.isReplayBadOffset = true;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port));
        client.Submit(LobbyClient::Command::Open, "replay offset");
        Await(client, [](const auto& state) { return state.isConnected; });
        client.Submit(LobbyClient::Command::ReplayManifest, "replay-match " + std::string(32, 'a'));
        Await(client, [](const auto& state) { return state.phase == LobbyClient::Phase::Failed; });
        Check(client.Snapshot().replayPath.empty() && !client.Snapshot().isReplayReady);
    }
    {
        // 永続プロフィールごとの分離と、ゲスト履歴が保存内容を変更しないことを確認します。
        const auto profileId = UserIdUtility::Create();
        const auto otherId = UserIdUtility::Create();
        const auto directory = std::filesystem::current_path() / "Artifacts/GoBattle/measurements" /
            ("ReplayHistory-" + UserIdUtility::ToString(profileId));
        LobbyClient::State assignment;
        assignment.matchId = "history-match";
        Check(UserIdUtility::Parse("00112233-4455-6677-8899-aabbccddeeff", assignment.joinIdentity));
        ReplayHistory history;
        Check(history.Configure(profileId, true, directory));
        Check(history.Remember("tls://example.com:443", assignment, 17, "Copper Yard"));
        Check(history.Remember("tls://example.com:443", assignment, 17, "Copper Yard"));
        Check(history.GetEntries().size() == 1);
        Check(history.GetEntries()[0].RequestPayload() == "history-match 8cbfa159363af68f4d221b6f8828507d");
        const auto path = directory / (UserIdUtility::ToString(profileId) + ".hkhistory");
        {
            std::ifstream input(path, std::ios::binary);
            const std::string saved((std::istreambuf_iterator<char>(input)), {});
            Check(saved.starts_with("HKREPLAYHISTORY 3\n") &&
                saved.find("00112233-4455-6677-8899-aabbccddeeff") == std::string::npos &&
                saved.find("00112233445566778899aabbccddeeff") == std::string::npos);
        }
        ReplayHistory restored;
        Check(restored.Configure(profileId, true, directory));
        Check(restored.GetEntries().size() == 1 && restored.GetEntries()[0].clientId == 17 &&
            restored.GetEntries()[0].viewIdentity == history.GetEntries()[0].viewIdentity &&
            restored.GetEntries()[0].mapName == "Copper Yard");
        ReplayHistory other;
        Check(other.Configure(otherId, true, directory) && other.GetEntries().empty());
        ReplayHistory guest;
        Check(guest.Configure(profileId, false, directory));
        assignment.matchId = "guest-match";
        Check(guest.Remember("tls://example.com:443", assignment, 18));
        Check(restored.Configure(profileId, true, directory) && restored.GetEntries()[0].matchId == "history-match");
        assignment.joinIdentity = {};
        Check(!guest.Remember("tls://example.com:443", assignment, 19) && guest.GetEntries().size() == 1);
        for (int version : {1, 2})
        {
            // 旧開発版の生の参加券を読み込んでも、読み込み終了時に閲覧資格へ置き換えます。
            std::ofstream legacy(path, std::ios::binary | std::ios::trunc);
            legacy << "HKREPLAYHISTORY " << version << '\n'
                << "1 17 \"tls://example.com:443\" \"history-match\" \"00112233-4455-6677-8899-aabbccddeeff\"";
            if (version == 2)
            {
                legacy << " \"Copper Yard\"";
            }
            legacy << '\n';
            legacy.close();
            Check(restored.Configure(profileId, true, directory));
            Check(restored.GetEntries()[0].RequestPayload() == "history-match 8cbfa159363af68f4d221b6f8828507d");
            std::ifstream migrated(path, std::ios::binary);
            const std::string migratedText((std::istreambuf_iterator<char>(migrated)), {});
            Check(migratedText.starts_with("HKREPLAYHISTORY 3\n") && migratedText.find("00112233") == std::string::npos);
        }
        std::ofstream corrupt(path, std::ios::binary | std::ios::trunc);
        corrupt << "invalid";
        corrupt.close();
        Check(!restored.Configure(profileId, true, directory) && restored.GetEntries().empty());
        Check(!restored.Remember("tls://example.com:443", assignment, 17));
        std::filesystem::remove(path);
        std::filesystem::remove(directory);
    }
    {
        Server server;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port));
        Check(client.Snapshot().phase == LobbyClient::Phase::Closed);
        auto id = client.Submit(LobbyClient::Command::Open, "テスト");
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.isLatencyKnown;
              });
        auto state = client.Snapshot();
        Check(state.rttMilliseconds == 49 && state.participantCount == 3 && state.playerName == "テスト");
        Check(server.pongs == 1);
        const auto firstId = state.playerId;
        for (int mode = 1; mode <= 5; ++mode)
        {
            const auto modeRequest = client.Submit(LobbyClient::Command::Ready, std::to_string(mode));
            Await(client, [&](const auto& snapshot)
            {
                return snapshot.completedCommand == modeRequest && snapshot.phase == LobbyClient::Phase::Queued;
            });
            Check(server.readyMode == mode);
            const auto cancelRequest = client.Submit(LobbyClient::Command::Cancel);
            Await(client, [&](const auto& snapshot)
            {
                return snapshot.completedCommand == cancelRequest && snapshot.phase == LobbyClient::Phase::Idle;
            });
            Check(server.readyMode == 0);
        }

        id = client.Submit(LobbyClient::Command::Ready);
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.readyCount == 1;
              });
        id = client.Submit(LobbyClient::Command::Cancel);
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.phase == LobbyClient::Phase::Idle;
              });
        client.Submit(LobbyClient::Command::Chat, "こんにちは");
        Await(client,
              [](const auto& _s)
              {
                  return _s.chatMessages.size() == 1;
              });
        Check(client.Snapshot().chatMessages.front().text == "こんにちは");
        server.isReserved = true;
        id = client.Submit(LobbyClient::Command::Ready);
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.phase == LobbyClient::Phase::Assigned;
              });
        id = client.Submit(LobbyClient::Command::Cancel);
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id;
              });
        Check(client.Snapshot().phase == LobbyClient::Phase::Assigned);
        id = client.Submit(LobbyClient::Command::BattleFailed, "match1");
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id && _s.phase == LobbyClient::Phase::Idle;
              });
        Check(server.failures == 1);
        id = client.Submit(LobbyClient::Command::Ready);
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id;
              });
        client.Submit(LobbyClient::Command::BattleSucceeded, "match1");
        Await(client,
              [](const auto& _s)
              {
                  return _s.isBattleTransferred;
              });
        Check(!client.Snapshot().isConnected && server.transfers == 1);
        id = client.Submit(LobbyClient::Command::Open, "テスト");
        Await(client,
              [&](const auto& _s)
              {
                  return _s.completedCommand >= id;
              });
        Check(client.Snapshot().phase == LobbyClient::Phase::Idle && client.Snapshot().playerId != firstId &&
              client.Snapshot().chatMessages.empty());
        server.isMalformed = true;
        client.Submit(LobbyClient::Command::Ready);
        Await(client,
              [](const auto& _s)
              {
                  return _s.phase == LobbyClient::Phase::Failed;
              });
    }
    {
        Server server;
        server.isSilent = true;
        LobbyClient::TcpSettings settings;
        settings.commandTimeoutMilliseconds = 100;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port), settings);
        client.Submit(LobbyClient::Command::Open, "timeout");
        Await(client,
              [](const auto& _s)
              {
                  return _s.phase == LobbyClient::Phase::Failed;
              });
        Check(client.Snapshot().message.find("timed out") != std::string::npos);
    }
    {
        Server server;
        LobbyClient client("tcp://127.0.0.1:" + std::to_string(server.port));
        client.Submit(LobbyClient::Command::Open, "exit");
        Await(client,
              [](const auto& _s)
              {
                  return _s.isConnected;
              });
        server.isSilent = true;
        client.Submit(LobbyClient::Command::Ready);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        client.Submit(LobbyClient::Command::Chat, "queued");
        const auto started = std::chrono::steady_clock::now();
        client.Submit(LobbyClient::Command::Leave);
        Await(client,
              [](const auto& _s)
              {
                  return _s.phase == LobbyClient::Phase::Closed;
              });
        Check(std::chrono::steady_clock::now() - started < std::chrono::seconds(1));
    }
    WSACleanup();
    std::cout << "PASS " << checks << " TCP client checks\n";
}
