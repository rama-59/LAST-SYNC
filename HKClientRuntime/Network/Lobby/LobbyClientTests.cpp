// Standalone contract tests; intentionally excluded from the runtime library.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include "LobbyClient.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#pragma comment(lib, "ws2_32.lib")

namespace
{
    int checks = 0;
    void Check(bool value)
    {
        ++checks;
        if (!value)
        {
            std::cerr << "Lobby contract check failed: " << checks << '\n';
            std::exit(1);
        }
    }

    // Real HTTP traffic on an ephemeral loopback port, with no external service.
    class TestLobby
    {
    public:
        TestLobby()
        {
            WSADATA data{};
            Check(WSAStartup(MAKEWORD(2, 2), &data) == 0);
            listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            Check(listener != INVALID_SOCKET);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Check(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
            int length = sizeof(address);
            Check(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0);
            port = ntohs(address.sin_port);
            Check(listen(listener, 8) == 0);
            worker = std::thread([this] { Run(); });
        }
        ~TestLobby()
        {
            stop = true;
            worker.join();
            closesocket(listener);
            WSACleanup();
        }
        std::atomic<int> phase = 0, sessions = 0, ready = 0, rejoined = 0, leaves = 0, badAuth = 0;
        std::atomic<bool> rejectRejoin = false;
        unsigned short port = 0;
    private:
        void Run()
        {
            while (!stop)
            {
                fd_set readers;
                FD_ZERO(&readers);
                FD_SET(listener, &readers);
                timeval timeout{0, 50000};
                if (select(0, &readers, nullptr, nullptr, &timeout) != 1)
                {
                    continue;
                }
                SOCKET client = accept(listener, nullptr, nullptr);
                if (client == INVALID_SOCKET)
                {
                    continue;
                }
                DWORD receiveTimeout = 2000;
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&receiveTimeout), sizeof(receiveTimeout));
                std::string request;
                char bytes[1024];
                while (request.find("\r\n\r\n") == std::string::npos && request.size() < 8192)
                {
                    const int received = recv(client, bytes, sizeof(bytes), 0);
                    if (received <= 0)
                    {
                        break;
                    }
                    request.append(bytes, received);
                }
                std::string body = "OK";
                bool authorized = true;
                if (request.starts_with("POST /session "))
                {
                    ++sessions;
                    body = std::string(64, 'a');
                }
                else
                {
                    authorized = request.find("Authorization: Bearer " + std::string(64, 'a')) != std::string::npos;
                    if (!authorized)
                    {
                        ++badAuth;
                    }
                    if (request.starts_with("POST /ready "))
                    {
                        ++ready;
                        phase = 1;
                    }
                    if (request.starts_with("POST /cancel "))
                    {
                        phase = 0;
                    }
                    if (request.starts_with("POST /rejoin "))
                    {
                        ++rejoined;
                    }
                    if (request.starts_with("POST /leave "))
                    {
                        ++leaves;
                        phase = 0;
                    }
                    if (request.starts_with("GET /state "))
                    {
                        switch (phase.load())
                        {
                        case 0: body = "idle"; break;
                        case 1: body = "queued"; break;
                        case 2: body = "assigned 127.0.0.1 54000 0123456789abcdef0123456789abcdef match1"; break;
                        case 3: body = "playing 127.0.0.1 54000 0123456789abcdef0123456789abcdef match1"; break;
                        case 4: body = "result 2:3:1:1 5:1:3:0"; break;
                        case 5: body = "idle 127.0.0.1 54000 0123456789abcdef0123456789abcdef match1"; break;
                        default: body = std::string(3000, 'x'); break;
                        }
                    }
                }
                const bool conflict = rejectRejoin && request.starts_with("POST /rejoin ");
                const char* status = "200 OK";
                if (!authorized)
                {
                    status = "401 Unauthorized";
                }
                else if (conflict)
                {
                    status = "409 Conflict";
                }
                const std::string response = std::string("HTTP/1.1 ") + status
                    + "\r\nConnection: close\r\nContent-Type: text/plain\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                send(client, response.data(), static_cast<int>(response.size()), 0);
                closesocket(client);
            }
        }
        SOCKET listener = INVALID_SOCKET;
        std::atomic<bool> stop = false;
        std::thread worker;
    };

    void Await(LobbyClient& client, LobbyClient::Phase phase, std::uint64_t command = 0)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto state = client.Snapshot();
            if (state.phase == phase)
            {
                if (state.completedCommand >= command)
                {
                    Check(true);
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::cerr << "Await phase " << static_cast<int>(phase) << ", observed " << static_cast<int>(client.Snapshot().phase)
            << ", completed command " << client.Snapshot().completedCommand << ", diagnostic " << client.Snapshot().message << '\n';
        Check(false);
    }
}

int main()
{
    using Phase = LobbyClient::Phase;
    LobbyClient::State state;
    for (const auto* text : { "idle", "queued", "preparing", "failed startup timeout", "result winner=2 score=10" })
    {
        Check(LobbyClient::ParseState(text, state));
    }
    Check(state.phase == Phase::Result && state.message == "winner=2 score=10");
    const std::string token = "0123456789abcdef0123456789abcdef";
    Check(LobbyClient::ParseState("assigned 127.0.0.1 54000 " + token + " match1", state));
    Check(state.phase == Phase::Assigned && state.port == 54000 && state.host == "127.0.0.1");
    Check(state.joinIdentity.m_bytes.front() == 0x01 && state.joinIdentity.m_bytes.back() == 0xef);
    Check(LobbyClient::ParseState("playing ::1 65535 " + token + " match1", state));
    Check(state.phase == Phase::Playing && state.port == 65535);
    Check(LobbyClient::ParseState("idle 127.0.0.1 54000 " + token + " match1", state));
    Check(state.phase == Phase::Idle && state.matchId == "match1" && state.joinIdentity.m_bytes.back() == 0xef);
    for (const auto* text : { "", "unknown", "idle extra", "queued\nidle", "assigned host 54000", "assigned host -1 x y", "result bad\rtext" })
    {
        Check(!LobbyClient::ParseState(text, state));
    }
    for (const auto* port : { "0", "65536", "1x", "+1", "-1", "999999999999999999999" })
    {
        Check(!LobbyClient::ParseState("assigned host " + std::string(port) + " " + token + " match1", state));
    }
    Check(!LobbyClient::ParseState("assigned host 1 " + token + " match1 extra", state));
    Check(!LobbyClient::ParseState("assigned host 1 " + token.substr(1) + " match1", state));
    Check(!LobbyClient::ParseState("assigned host 1 " + std::string(32, '0') + " match1", state));
    Check(!LobbyClient::ParseState("assigned host 1 " + std::string(32, 'g') + " match1", state));
    Check(!LobbyClient::ParseState("assigned " + std::string(254, 'a') + " 1 " + token + " match1", state));
    Check(!LobbyClient::ParseState("result " + std::string(2049, 'a'), state));
    Check(!LobbyClient::ParseState(std::string("idle\0", 5), state));
    Check(LobbyClient::FormatMatchResult("2:3:1:1 5:1:3:0") == "Player 2: 3 kills / 1 death (Winner)\nPlayer 5: 1 kill / 3 deaths");
    Check(LobbyClient::FormatMatchResult("1:0:0:0") == "Player 1: 0 kills / 0 deaths");
    Check(LobbyClient::FormatMatchResult("4294967295:65535:65535:1") == "Player 4294967295: 65535 kills / 65535 deaths (Winner)");
    Check(LobbyClient::FormatMatchResult("1:2:1:1 2:2:1:1") == "Player 1: 2 kills / 1 death (Winner)\nPlayer 2: 2 kills / 1 death (Winner)");
    for (const auto* detail : { "", "   " })
    {
        Check(LobbyClient::FormatMatchResult(detail) == "Match complete. No player results were reported.");
    }
    for (const auto* detail : { "0:1:2:0", "1:65536:0:1", "1:0:65536:1", "1:0:0:2", "1:-1:0:0", "1:+1:0:0", "4294967296:0:0:0",
        "1:2:3", "1:2:3:0:1", "1::3:0", "1:2:3:", "1:2:3:0 1:3:2:1", "1:2:3:0 malformed", "winner=2", "1:2:3:0\n" })
    {
        Check(LobbyClient::FormatMatchResult(detail) == "Match complete. Player results could not be displayed.");
    }
    Check(LobbyClient::FormatMatchResult(std::string(1025, ' ')) == "Match complete. Player results could not be displayed.");
    for (const auto* url : { "http://127.0.0.1:8080", "http://localhost:8080", "http://[::1]:8080", "https://example.com", "https://example.com/lobby/" })
    {
        Check(LobbyClient::IsAllowedUrl(url));
    }
    for (const auto* url : { "", "http://example.com", "http://192.168.1.2:8080", "ftp://127.0.0.1", "https://user:secret@example.com", "https://example.com/?q=x", "https://example.com/#fragment", "https://example.com\r\nX:test" })
    {
        Check(!LobbyClient::IsAllowedUrl(url));
    }
    // Merely constructing a client must not create a remote session.
    {
        LobbyClient lobby("http://127.0.0.1:1");
        Check(lobby.Snapshot().phase == Phase::Closed);
    }
    {
        TestLobby server;
        {
            LobbyClient client("http://127.0.0.1:" + std::to_string(server.port));
            std::this_thread::sleep_for(std::chrono::milliseconds(550));
            Check(server.sessions == 0 && server.ready == 0);
            Await(client, Phase::Idle, client.Submit(LobbyClient::Command::Open));
            Check(server.sessions == 1 && server.ready == 0);
            Await(client, Phase::Queued, client.Submit(LobbyClient::Command::Ready));
            Check(server.ready == 1);
            server.phase = 2;
            Await(client, Phase::Assigned);
            const auto identity = client.Snapshot().joinIdentity;
            Await(client, Phase::Assigned, client.Submit(LobbyClient::Command::Rejoin));
            Check(server.rejoined == 1 && client.Snapshot().joinIdentity == identity);
            server.phase = 3;
            Await(client, Phase::Playing);
            server.phase = 5;
            Await(client, Phase::Idle);
            Check(client.Snapshot().matchId == "match1" && client.Snapshot().joinIdentity == identity);
            server.rejectRejoin = true;
            Await(client, Phase::Failed, client.Submit(LobbyClient::Command::Rejoin));
            Check(client.Snapshot().associationExpired);
            server.rejectRejoin = false;
            Await(client, Phase::Idle, client.Submit(LobbyClient::Command::Open));
            server.phase = 4;
            Await(client, Phase::Result);
            Check(LobbyClient::FormatMatchResult(client.Snapshot().message) == "Player 2: 3 kills / 1 death (Winner)\nPlayer 5: 1 kill / 3 deaths");
            Await(client, Phase::Idle, client.Submit(LobbyClient::Command::Leave));
            Await(client, Phase::Idle, client.Submit(LobbyClient::Command::Open));
            Check(server.sessions == 1); // Reopen retains the in-memory session.
            Await(client, Phase::Queued, client.Submit(LobbyClient::Command::Ready));
            Await(client, Phase::Idle, client.Submit(LobbyClient::Command::Cancel));
            server.phase = 6;
            Await(client, Phase::Failed);
            server.phase = 0;
            Await(client, Phase::Idle, client.Submit(LobbyClient::Command::Open));
            Check(server.badAuth == 0);
        }
        Check(server.leaves >= 2); // Explicit leave plus shutdown cleanup.
    }
    std::cout << "Lobby client contract: " << checks << " checks passed\n";
}
