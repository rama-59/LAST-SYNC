#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "01-Core/UserId.h"

// 通信ワーカーだけが接続とHTTP認証トークンを所有する。
// 描画側には状態のコピーを公開し、接続の破棄や受信バッファを直接操作させない。
class LobbyClient final
{
public:
    static constexpr std::size_t MATCH_MODE_COUNT = 6;

    enum class Phase
    {
        Closed,
        Connecting,
        Idle,
        Queued,
        Preparing,
        Assigned,
        Playing,
        Result,
        Failed
    };

    enum class Command
    {
        Open,
        Ready,
        Cancel,
        Rejoin,
        Leave,
        Chat,
        BattleFailed,
        BattleSucceeded,
        MapManifest,
        MapChunk,
        ReplayManifest,
        ReplayChunk
    };

    struct ChatMessage
    {
        std::uint32_t unixSeconds = 0;
        std::string name;
        std::string text;
    };

    // 未確定の期限・表示件数は、呼び出し側から変更できる設定としてまとめる。
    struct TcpSettings
    {
        std::string lanHost; //!< LAN用のIPv4接続先です。TLSの証明書照合名はURLから変更しません。
        std::uint32_t connectTimeoutMilliseconds = 5000;
        std::uint32_t tlsHandshakeTimeoutMilliseconds = 10000;
        std::uint32_t tlsShutdownTimeoutMilliseconds = 200;
        std::uint32_t commandTimeoutMilliseconds = 15000;
        std::uint32_t receiveTimeoutMilliseconds = 95000;
        std::size_t chatDisplayLimit = 200;
    };

    struct State
    {
        // リプレイは別のLobbyClientから取得できます。パスはそのクライアントの破棄まで有効です。
        bool isReplayReady = false, isReplayDownloadFailed = false;
        std::string replayPath, replayError;
        std::uint32_t replayReceivedBytes = 0, replayTotalBytes = 0;
        bool isMapReady = false, isMapDownloadFailed = false;
        std::string mapPath, mapError;
        std::uint32_t mapReceivedBytes = 0, mapTotalBytes = 0;
        std::uint64_t mapFingerprint = 0;
        // 戦闘サーバーへの割り当て。joinIdentityはUDP参加に必要な一時認証情報。
        Phase phase = Phase::Closed;
        std::string host;
        std::uint16_t port = 0;
        UserId joinIdentity{};
        std::string matchId;
        std::string message;
        bool remoteFailure = false;
        bool associationExpired = false;

        // revisionは表示へ公開した状態の更新番号、completedCommandは結果を反映した操作の番号。
        std::uint64_t revision = 0;
        std::uint64_t completedCommand = 0;

        // 以下はTCPロビーが確定した表示情報。UIが人数やReadyを先行更新しない。
        std::string playerId;
        std::string playerName;
        std::uint32_t participantCount = 0;
        std::uint32_t readyCount = 0;
        std::optional<std::array<std::uint32_t, MATCH_MODE_COUNT>> readyCountByMode;
        std::optional<std::chrono::steady_clock::time_point> forceStartDeadline;

        // RTTは往復時間。最初のPing/Pongが済むまでは未知値として扱う。
        std::uint32_t rttMilliseconds = 0;
        bool isLatencyKnown = false;
        bool isConnected = false;
        bool isBattleTransferred = false;
        bool isChatPending = false;

        // 送信できなかった本文を入力欄へ戻すための情報。件数が増えた時だけ新しい拒否として扱う。
        std::uint32_t chatRejectionCount = 0;
        std::string rejectedChatText;

        std::vector<ChatMessage> chatMessages;
    };

    explicit LobbyClient(std::string url);
    LobbyClient(std::string _url, TcpSettings _settings);
    ~LobbyClient();
    LobbyClient(const LobbyClient&) = delete;
    LobbyClient& operator=(const LobbyClient&) = delete;
    // 描画側は操作をキューへ積む。受付番号を返し、受付できなかった場合は0を返す。
    std::uint64_t Submit(Command command, std::string _payload = {});
    // 通信ワーカーが最後に公開した状態を、所有権を共有せずに取得する。
    State Snapshot() const;
    bool IsTcp() const;
    /** @brief 接続先の保存用URLを取得します。 @return コンストラクターで指定したURLです。 */
    const std::string& GetUrl() const { return m_url; }

    // HTTPの状態応答を検証する。参加用の一時IDを含むため、本文はログへ出さない。
    static bool ParseState(const std::string& text, State& state);
    static bool IsAllowedUrl(const std::string& url);
    /** @brief LAN経路に使えるプライベートIPv4またはループバックか検証します。 @param[in] _host IPv4です。 @return 使用可能ならtrueです。 */
    static bool IsAllowedLanHost(const std::string& _host);
    // サーバーが通知したID・戦績・勝者フラグを表示用の文へ変換する。
    static std::string FormatMatchResult(const std::string& detail);

private:
    void Run();
    void RunTcp();
    void Publish(State state);

    std::string m_url;
    mutable std::mutex m_mutex;
    std::condition_variable m_wake;

    struct PendingCommand
    {
        Command command;
        std::uint64_t id;
        std::string payload;
        std::string chatMessageId; // 再接続しても同じ投稿には同じIDを使う。
    };

    std::deque<PendingCommand> m_commands;
    std::uint64_t m_nextCommand = 0;
    std::uint64_t m_completedCommand = 0; // ワーカーだけが更新し、PublishでStateへ写す。
    State m_state;
    bool m_stop = false;
    bool isChatPending = false; // m_mutexで保護し、保存応答待ちの連打を防ぐ。
    TcpSettings tcpSettings;
    std::thread m_worker;
};
