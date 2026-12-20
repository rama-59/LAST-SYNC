#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ControllerClient
{
    std::uint32_t clientId = 0;
    std::string playerId, name, address, addressSource, vmId;
    std::uint64_t connectedMs = 0, lastReceiveMs = 0, rttAgeMs = 0;
    double rttMs = 0, jitterMs = 0;
    bool hasRtt = false, confirmed = false;
};

struct ControllerMonitor
{
    std::string instanceId, matchId, phase;
    int protocolVersion = 0, capacity = 0;
    std::uint64_t uptimeMs = 0, elapsedMs = 0;
    std::vector<ControllerClient> clients;
};

// 管理用の値だけを持つ。C++ の Simulation やゲーム接続は所有しない。
struct ControllerSettings
{
    int snapshotIntervalTicks = 3;
    int remoteInterpolationDelayMs = 100;
    float remoteCorrectionSpeed = 2.5f;
    int maxRewindMs = 250;
    int rewindWarningToleranceMs = 100;
    bool operator==(const ControllerSettings&) const = default;
};

struct ControllerSnapshot
{
    std::string instanceId;
    std::uint64_t revision = 0;
    std::uint32_t networkRevision = 0;
    std::uint32_t appliedTick = 0;
    ControllerSettings settings;
    int connectedClients = 0;
    std::string mode;
    std::string udp;
    std::string mapFingerprint;
};

struct ControllerConnection
{
    std::string vmId, matchId;
    std::string endpoint;
    std::string httpHost; // HTTP authority; transport always stays on loopback.
    std::string token;
    unsigned short port = 0;
};

struct ControllerReply
{
    std::string adminJson;
    bool hasOverview = false;
    int lobbyClients = 0, activeMatches = 0, maxMatches = 0;
    bool hasMonitor = false;
    ControllerMonitor monitor;
    bool received = false;
    unsigned long httpStatus = 0;
    bool hasState = false;
    ControllerSnapshot state;
    std::string requestId;
    std::string result;
    std::string error;
};

bool ValidateControllerSettings(const ControllerSettings& settings);
bool ParseControllerEndpoint(const std::string& endpoint, unsigned short& port);
bool LoadControllerConnection(ControllerConnection& connection, std::string& error);
std::string NewControllerRequestId();
std::string EncodeControllerApply(const ControllerSnapshot& state, const ControllerSettings& settings,
                                  const std::string& requestId);
ControllerReply DecodeControllerReply(unsigned long status, const std::string& body, bool stateOnly);
ControllerReply SendControllerRequest(const ControllerConnection& connection, const std::wstring& method,
                                     const std::wstring& path, const std::string& body, bool stateOnly);
int RunControllerSelfTests();
int RunControllerApiCheck(const ControllerConnection& connection);
// サイズ・型・件数を確認し、管理監視の応答だけを復号します。
ControllerReply DecodeControllerMonitor(unsigned long status, const std::string& body);
// ホスト管理操作の応答をサイズとJSON構文を検査して読み取ります。
ControllerReply DecodeControllerControl(unsigned long status, const std::string& body);
