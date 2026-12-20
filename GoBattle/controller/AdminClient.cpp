#include "AdminClient.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <array>
#include <charconv>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>
#include <string_view>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "windowsapp.lib")

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
// HTTP ハンドルだけを閉じる。GUI 終了で Go のプロセスや stdin を閉じない。
struct HttpHandle
{
    HINTERNET value = nullptr;
    ~HttpHandle() { if (value != nullptr) { WinHttpCloseHandle(value); } }
};

bool IsHex(const std::string& value, std::size_t length)
{
    if (value.size() != length) { return false; }
    for (const char character : value)
    {
        if (std::string_view("0123456789abcdef").find(character) == std::string_view::npos)
        {
            return false;
        }
    }
    return true;
}

std::string ReadEnvironment(const wchar_t* name)
{
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) { return {}; }
    if (size > 256) { return {}; }
    std::vector<wchar_t> buffer(size);
    const DWORD copied = GetEnvironmentVariableW(name, buffer.data(), size);
    if (copied == 0) { return {}; }
    if (copied >= size) { return {}; }
    return winrt::to_string(std::wstring_view(buffer.data(), copied));
}

// JSON number の精度を越えた Revision を丸めて別の要求へ使用しない。
std::uint64_t ReadInteger(const JsonObject& object, const wchar_t* name, std::uint64_t maximum)
{
    const double number = object.GetNamedNumber(name);
    if (!std::isfinite(number)) { throw std::runtime_error("non-finite number"); }
    if (number < 0) { throw std::runtime_error("negative integer"); }
    if (std::floor(number) != number) { throw std::runtime_error("fractional integer"); }
    if (number > static_cast<double>(maximum)) { throw std::runtime_error("integer range"); }
    return static_cast<std::uint64_t>(number);
}

ControllerSnapshot ReadState(const JsonObject& object)
{
    ControllerSnapshot state;
    state.instanceId = winrt::to_string(object.GetNamedString(L"instance_id"));
    if (!IsHex(state.instanceId, 32)) { throw std::runtime_error("instance identity"); }
    state.revision = ReadInteger(object, L"revision", 9007199254740991ULL);
    if (state.revision == 0) { throw std::runtime_error("zero revision"); }
    state.networkRevision = static_cast<std::uint32_t>(ReadInteger(object, L"network_revision", UINT32_MAX));
    state.appliedTick = static_cast<std::uint32_t>(ReadInteger(object, L"applied_tick", UINT32_MAX));
    state.connectedClients = static_cast<int>(ReadInteger(object, L"connected_clients", 20));
    state.mode = winrt::to_string(object.GetNamedString(L"mode"));
    if (state.mode != "standalone")
    {
        if (state.mode != "lobby-managed") { throw std::runtime_error("unknown mode"); }
    }
    state.udp = winrt::to_string(object.GetNamedString(L"udp"));
    state.mapFingerprint = winrt::to_string(object.GetNamedString(L"map_fingerprint"));
    if (state.udp.size() > 128) { throw std::runtime_error("endpoint length"); }
    if (!IsHex(state.mapFingerprint, 16)) { throw std::runtime_error("map fingerprint"); }
    const JsonObject settings = object.GetNamedObject(L"settings");
    state.settings.snapshotIntervalTicks = static_cast<int>(ReadInteger(settings, L"snapshot_interval_ticks", 60));
    state.settings.remoteInterpolationDelayMs = static_cast<int>(ReadInteger(settings, L"remote_interpolation_delay_ms", 1000));
    const double speed = settings.GetNamedNumber(L"remote_correction_speed");
    if (!std::isfinite(speed)) { throw std::runtime_error("non-finite speed"); }
    if (speed < 0) { throw std::runtime_error("speed range"); }
    if (speed > 10) { throw std::runtime_error("speed range"); }
    state.settings.remoteCorrectionSpeed = static_cast<float>(speed);
    state.settings.maxRewindMs = static_cast<int>(ReadInteger(settings, L"max_rewind_ms", 500));
    state.settings.rewindWarningToleranceMs = static_cast<int>(ReadInteger(settings, L"rewind_warning_tolerance_ms", 1000));
    if (!ValidateControllerSettings(state.settings)) { throw std::runtime_error("settings range"); }
    return state;
}

JsonObject SettingsObject(const ControllerSettings& settings)
{
    JsonObject object;
    object.SetNamedValue(L"snapshot_interval_ticks", JsonValue::CreateNumberValue(settings.snapshotIntervalTicks));
    object.SetNamedValue(L"remote_interpolation_delay_ms", JsonValue::CreateNumberValue(settings.remoteInterpolationDelayMs));
    object.SetNamedValue(L"remote_correction_speed", JsonValue::CreateNumberValue(settings.remoteCorrectionSpeed));
    object.SetNamedValue(L"max_rewind_ms", JsonValue::CreateNumberValue(settings.maxRewindMs));
    object.SetNamedValue(L"rewind_warning_tolerance_ms", JsonValue::CreateNumberValue(settings.rewindWarningToleranceMs));
    return object;
}
}

bool ValidateControllerSettings(const ControllerSettings& settings)
{
    if (settings.snapshotIntervalTicks < 1) { return false; }
    if (settings.snapshotIntervalTicks > 60) { return false; }
    if (settings.remoteInterpolationDelayMs < 0) { return false; }
    if (settings.remoteInterpolationDelayMs > 1000) { return false; }
    if (!std::isfinite(settings.remoteCorrectionSpeed)) { return false; }
    if (settings.remoteCorrectionSpeed < 0) { return false; }
    if (settings.remoteCorrectionSpeed > 10) { return false; }
    if (settings.maxRewindMs < 0) { return false; }
    if (settings.maxRewindMs > 500) { return false; }
    if (settings.rewindWarningToleranceMs < 0) { return false; }
    if (settings.rewindWarningToleranceMs > 1000) { return false; }
    return true;
}

bool ParseControllerEndpoint(const std::string& endpoint, unsigned short& port)
{
    // DNS、URL、user-info、別ホストを許可しない。認証値の送信先をこの PC に限定する。
    const std::string prefix = "127.0.0.1:";
    if (!endpoint.starts_with(prefix)) { return false; }
    const std::string number = endpoint.substr(prefix.size());
    if (number.empty()) { return false; }
    unsigned int parsed = 0;
    const std::from_chars_result result = std::from_chars(number.data(), number.data() + number.size(), parsed);
    if (result.ec != std::errc{}) { return false; }
    if (result.ptr != number.data() + number.size()) { return false; }
    if (parsed == 0) { return false; }
    if (parsed > 65535) { return false; }
    if (number != std::to_string(parsed)) { return false; }
    port = static_cast<unsigned short>(parsed);
    return true;
}

bool LoadControllerConnection(ControllerConnection& connection, std::string& error)
{
    connection.endpoint = ReadEnvironment(L"HK_BATTLE_ADMIN_ENDPOINT");
    connection.token = ReadEnvironment(L"HK_BATTLE_ADMIN_TOKEN");
    connection.httpHost = ReadEnvironment(L"HK_BATTLE_ADMIN_HTTP_HOST");
    if (connection.httpHost.empty()) { connection.httpHost = connection.endpoint; }
    unsigned short authorityPort = 0;
    if (!ParseControllerEndpoint(connection.httpHost, authorityPort))
    {
        error = "Invalid admin HTTP Host: expected 127.0.0.1:port.";
        return false;
    }
    if (!ParseControllerEndpoint(connection.endpoint, connection.port))
    {
        error = "管理接続先がありません。開発用ランチャーから起動してください。";
        return false;
    }
    if (!IsHex(connection.token, 64))
    {
        error = "起動時の管理認証がありません。開発用ランチャーから起動してください。";
        return false;
    }
    return true;
}

std::string NewControllerRequestId()
{
    std::array<unsigned char, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    {
        throw std::runtime_error("request id generation failed");
    }
    const char* digits = "0123456789abcdef";
    std::string text;
    for (const unsigned char value : bytes)
    {
        text.push_back(digits[value >> 4]);
        text.push_back(digits[value & 15]);
    }
    return text;
}

std::string EncodeControllerApply(const ControllerSnapshot& state, const ControllerSettings& settings,
                                  const std::string& requestId)
{
    if (!IsHex(requestId, 32)) { throw std::runtime_error("request id"); }
    if (!IsHex(state.instanceId, 32)) { throw std::runtime_error("instance id"); }
    if (state.revision == 0) { throw std::runtime_error("revision"); }
    if (state.revision > 9007199254740991ULL) { throw std::runtime_error("revision"); }
    if (!ValidateControllerSettings(settings)) { throw std::runtime_error("settings"); }
    JsonObject object;
    object.SetNamedValue(L"request_id", JsonValue::CreateStringValue(winrt::to_hstring(requestId)));
    object.SetNamedValue(L"instance_id", JsonValue::CreateStringValue(winrt::to_hstring(state.instanceId)));
    object.SetNamedValue(L"expected_revision", JsonValue::CreateNumberValue(static_cast<double>(state.revision)));
    object.SetNamedValue(L"settings", SettingsObject(settings));
    return winrt::to_string(object.Stringify());
}

ControllerReply DecodeControllerReply(unsigned long status, const std::string& body, bool stateOnly)
{
    ControllerReply reply;
    reply.received = true;
    reply.httpStatus = status;
    try
    {
        if (body.size() > 65536) { throw std::runtime_error("response too large"); }
        const JsonObject object = JsonObject::Parse(winrt::to_hstring(body));
        if (status == 200)
        {
            if (stateOnly)
            {
                reply.state = ReadState(object);
            }
            else
            {
                reply.requestId = winrt::to_string(object.GetNamedString(L"request_id"));
                if (!IsHex(reply.requestId, 32)) { throw std::runtime_error("request identity"); }
                reply.result = winrt::to_string(object.GetNamedString(L"status"));
                if (reply.result != "applied")
                {
                    if (reply.result != "unchanged") { throw std::runtime_error("unknown result"); }
                }
                reply.state = ReadState(object.GetNamedObject(L"state"));
            }
            reply.hasState = true;
        }
        else
        {
            reply.error = winrt::to_string(object.GetNamedString(L"error"));
            if (reply.error.size() > 256) { reply.error = "server rejected request"; }
            if (object.HasKey(L"request_id"))
            {
                reply.requestId = winrt::to_string(object.GetNamedString(L"request_id"));
                if (!IsHex(reply.requestId, 32)) { throw std::runtime_error("rejection request identity"); }
            }
            if (object.HasKey(L"state"))
            {
                reply.state = ReadState(object.GetNamedObject(L"state"));
                reply.hasState = true;
            }
        }
    }
    catch (...)
    {
        // 壊れた応答の本文や認証ヘッダーをログへ出さず、結果不明として実値取得を促す。
        reply.received = false;
        reply.hasState = false;
        reply.error = "応答形式を確認できません。実値と要求結果を再取得してください。";
    }
    return reply;
}

// 監視応答の文字列は表示専用として長さと制御文字を検査します。
std::string ReadMonitorText(const JsonObject& object, const wchar_t* name, std::size_t maximum)
{
    std::string text = winrt::to_string(object.GetNamedString(name));
    if (text.size() > maximum) { throw std::runtime_error("monitor text limit"); }
    for (unsigned char c : text) { if (c < 32 || c == 127) { throw std::runtime_error("monitor control character"); } }
    return text;
}

// 未計測RTTはnullのまま保持し、ゼロ遅延と誤認させません。
ControllerReply DecodeControllerMonitor(unsigned long status, const std::string& body)
{
    if (status != 200) { return DecodeControllerReply(status, body, false); }
    ControllerReply reply;
    reply.httpStatus = status;
    try
    {
        if (body.size() > 32768) { throw std::runtime_error("monitor response limit"); }
        const JsonObject object = JsonObject::Parse(winrt::to_hstring(body));
        auto& monitor = reply.monitor;
        monitor.instanceId = ReadMonitorText(object, L"instance_id", 32);
        if (!IsHex(monitor.instanceId, 32)) { throw std::runtime_error("monitor identity"); }
        monitor.matchId = ReadMonitorText(object, L"match_id", 64);
        monitor.uptimeMs = ReadInteger(object, L"server_time_ms", 9007199254740991ULL);
        monitor.protocolVersion = static_cast<int>(ReadInteger(object, L"protocol_version", 65535));
        ReadInteger(object, L"applied_tick", UINT32_MAX);
        const auto match = object.GetNamedObject(L"match");
        monitor.phase = ReadMonitorText(match, L"phase", 16);
        if (monitor.phase != "waiting" && monitor.phase != "countdown" && monitor.phase != "running" && monitor.phase != "finished")
        { throw std::runtime_error("monitor phase"); }
        monitor.elapsedMs = ReadInteger(match, L"elapsed_ms", 9007199254740991ULL);
        monitor.capacity = static_cast<int>(ReadInteger(match, L"capacity", 20));
        if (monitor.capacity < 1) { throw std::runtime_error("monitor capacity"); }
        const auto clients = object.GetNamedArray(L"clients");
        if (clients.Size() > 20) { throw std::runtime_error("monitor count"); }
        for (const auto value : clients)
        {
            const auto item = value.GetObject();
            ControllerClient client;
            client.clientId = static_cast<std::uint32_t>(ReadInteger(item, L"client_id", UINT32_MAX));
            if (client.clientId == 0) { throw std::runtime_error("monitor client id"); }
            for (const auto& prior : monitor.clients)
            { if (prior.clientId == client.clientId) { throw std::runtime_error("duplicate monitor client"); } }
            client.playerId = ReadMonitorText(item, L"player_id", 64);
            if(item.HasKey(L"vm_id")){client.vmId=ReadMonitorText(item,L"vm_id",64);}
            client.name = ReadMonitorText(item, L"name", 64);
            client.address = ReadMonitorText(item, L"address", 128);
            client.addressSource = ReadMonitorText(item, L"address_source", 32);
            client.connectedMs = ReadInteger(item, L"connected_ms", 9007199254740991ULL);
            client.lastReceiveMs = ReadInteger(item, L"last_receive_ms", 9007199254740991ULL);
            client.confirmed = item.GetNamedBoolean(L"confirmed");
            const auto nullType = winrt::Windows::Data::Json::JsonValueType::Null;
            client.hasRtt = item.GetNamedValue(L"rtt_ms").ValueType() != nullType;
            if (client.hasRtt)
            {
                client.rttMs = item.GetNamedNumber(L"rtt_ms");
                client.jitterMs = item.GetNamedNumber(L"rtt_jitter_ms");
                client.rttAgeMs = ReadInteger(item, L"rtt_age_ms", 9007199254740991ULL);
                if (!std::isfinite(client.rttMs) || !std::isfinite(client.jitterMs) || client.rttMs < 0 || client.rttMs > 5000 || client.jitterMs < 0 || client.jitterMs > 5000)
                { throw std::runtime_error("monitor RTT range"); }
            }
            else if (item.GetNamedValue(L"rtt_jitter_ms").ValueType() != nullType || item.GetNamedValue(L"rtt_age_ms").ValueType() != nullType)
            { throw std::runtime_error("partial RTT"); }
            monitor.clients.push_back(std::move(client));
        }
        reply.received = reply.hasMonitor = true;
    }
    catch (...) { reply.error = "監視応答を確認できません。再取得してください。"; }
    return reply;
}

// loopback宛てにだけ認証付き要求を送り、応答を上限内で読み取ります。
ControllerReply SendControllerRequest(const ControllerConnection& connection, const std::wstring& method,
                                     const std::wstring& path, const std::string& body, bool stateOnly)
{
    ControllerReply failure;
    failure.error = "通信結果が不明です。設定を再送せず、実値または要求結果を確認してください。";
    unsigned short port = 0;
    if (!ParseControllerEndpoint(connection.endpoint, port)) { return failure; }
    if (!IsHex(connection.token, 64)) { return failure; }
    const std::string authority = connection.httpHost.empty() ? connection.endpoint : connection.httpHost;
    unsigned short authorityPort = 0;
    if (!ParseControllerEndpoint(authority, authorityPort)) { return failure; }
    if (body.size() > 4096) { return failure; }
    HttpHandle session{WinHttpOpen(L"HK GoBattle Controller", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (session.value == nullptr) { return failure; }
    WinHttpSetTimeouts(session.value, 2000, 2000, 3000, 3000);
    HttpHandle server{WinHttpConnect(session.value, L"127.0.0.1", port, 0)};
    if (server.value == nullptr) { return failure; }
    HttpHandle request{WinHttpOpenRequest(server.value, method.c_str(), path.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)};
    if (request.value == nullptr) { return failure; }
    // SSH may map a different local port. Preserve the remote API's exact Host check.
    // This header changes HTTP authority only, never the loopback socket destination.
    const std::wstring hostHeader = L"Host: " + std::wstring(winrt::to_hstring(authority).c_str());
    if (!WinHttpAddRequestHeaders(request.value, hostHeader.c_str(), static_cast<DWORD>(hostHeader.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) { return failure; }
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) { return failure; }
    std::wstring headers = std::wstring(L"Authorization: Bearer ") + winrt::to_hstring(connection.token).c_str() +
                                 L"\r\nContent-Type: application/json\r\n";
    for(const auto& target: {std::pair{L"X-HK-VM: ",connection.vmId},std::pair{L"X-HK-Match: ",connection.matchId}})
    {if(!target.second.empty()){if(target.second.size()>64||target.second.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos){return failure;}headers+=target.first;headers+=winrt::to_hstring(target.second).c_str();headers+=L"\r\n";}}
    if (!WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()),
                            const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                            static_cast<DWORD>(body.size()), 0)) { return failure; }
    if (!WinHttpReceiveResponse(request.value, nullptr)) { return failure; }
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) { return failure; }
    std::string response;
    std::array<char, 4096> buffer{};
    const ULONGLONG deadline = GetTickCount64() + 5000;
    for (;;)
    {
        // 少量ずつ返す相手でも永遠に GUI の終了を待たせない。
        if (GetTickCount64() >= deadline) { return failure; }
        DWORD count = 0;
        if (!WinHttpReadData(request.value, buffer.data(), static_cast<DWORD>(buffer.size()), &count)) { return failure; }
        if (count == 0) { break; }
        if (response.size() + count > 65536) { return failure; }
        response.append(buffer.data(), count);
    }
    if (path == L"/v1/servers" || path.starts_with(L"/v1/chat?") || path == L"/v1/roster" || path == L"/v1/kick" || path == L"/v1/match/cancel" || path.starts_with(L"/v1/operations/"))
    { return DecodeControllerControl(status, response); }
    if (path == L"/v1/clients") { return DecodeControllerMonitor(status, response); }
    if (path == L"/v1/overview" && status == 200)
    {
        try
        {
            const auto object = JsonObject::Parse(winrt::to_hstring(response));
            ControllerReply reply;
            reply.received = reply.hasOverview = true; reply.httpStatus = status;
            reply.lobbyClients = static_cast<int>(ReadInteger(object, L"lobby_clients", 1000000));
            reply.activeMatches = static_cast<int>(ReadInteger(object, L"active_matches", 10000));
            reply.maxMatches = static_cast<int>(ReadInteger(object, L"max_matches", 10000));
            return reply;
        }
        catch (...) { return failure; }
    }
    return DecodeControllerReply(status, response, stateOnly);
}

// 操作用応答はゲームstateと分離し、処理中・結果不明を成功に変換しません。
ControllerReply DecodeControllerControl(unsigned long status, const std::string& body)
{
    ControllerReply reply; reply.httpStatus=status;
    try
    {
        if(body.size()>65536){throw std::runtime_error("control size");}
        const auto object=JsonObject::Parse(winrt::to_hstring(body));
        reply.adminJson=body;reply.received=true;
        if(object.HasKey(L"request_id"))
        {
            reply.requestId=ReadMonitorText(object,L"request_id",32);
            if(!IsHex(reply.requestId,32)){throw std::runtime_error("control id");}
            reply.result=ReadMonitorText(object,L"status",32);
            if(reply.result!="pending"&&reply.result!="applied"&&reply.result!="rejected"&&reply.result!="failed"&&reply.result!="unknown") {throw std::runtime_error("control status");}
        }
        if(object.HasKey(L"error")){reply.error=ReadMonitorText(object,L"error",256);}
    }
    catch(...){reply.received=false;reply.adminJson.clear();reply.error="管理操作の応答を確認できません。";}
    return reply;
}

int RunControllerSelfTests()
{
    try
    {
        unsigned short port = 0;
        if (!ParseControllerEndpoint("127.0.0.1:28090", port)) { throw std::runtime_error("valid endpoint"); }
        for (const std::string endpoint : {"localhost:80", "0.0.0.0:80", "127.0.0.1:0", "127.0.0.1:65536",
                                           "127.0.0.1:80/path", "127.0.0.1:080", "127.0.0.1:80@evil"})
        {
            if (ParseControllerEndpoint(endpoint, port)) { throw std::runtime_error("unsafe endpoint"); }
        }
        ControllerSettings settings;
        if (!ValidateControllerSettings(settings)) { throw std::runtime_error("defaults"); }
        settings.remoteCorrectionSpeed = std::numeric_limits<float>::quiet_NaN();
        if (ValidateControllerSettings(settings)) { throw std::runtime_error("nan"); }
        settings = ControllerSettings{};
        settings.maxRewindMs = 501;
        if (ValidateControllerSettings(settings)) { throw std::runtime_error("rewind range"); }
        const std::string state = R"({"instance_id":"0123456789abcdef0123456789abcdef","revision":1,"network_revision":1,"applied_tick":17,"settings":{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100},"connected_clients":2,"mode":"standalone","udp":"127.0.0.1:27015","map_fingerprint":"0123456789abcdef"})";
        const ControllerReply reply = DecodeControllerReply(200, state, true);
        if (!reply.hasState) { throw std::runtime_error("state parse"); }
        const std::string monitor = R"({"instance_id":"0123456789abcdef0123456789abcdef","match_id":"match-1","applied_tick":10,"server_time_ms":1000,"protocol_version":26,"match":{"phase":"running","elapsed_ms":100,"capacity":20},"clients":[]})";
        if (!DecodeControllerMonitor(200, monitor).hasMonitor) { throw std::runtime_error("monitor parse"); }
        for (const auto bad : { "{", "{}" })
        { if (DecodeControllerMonitor(200, bad).received) { throw std::runtime_error("bad monitor accepted"); } }
        auto monitorObject = JsonObject::Parse(winrt::to_hstring(monitor));
        auto rows = winrt::Windows::Data::Json::JsonArray();
        const auto row = JsonObject::Parse(LR"({"client_id":2,"player_id":"7","name":"Synthetic","address":"203.0.113.5:4567","address_source":"trusted-proxy","connected_ms":1000,"last_receive_ms":10,"rtt_ms":50,"rtt_jitter_ms":2,"rtt_age_ms":500,"confirmed":true})");
        rows.Append(row); monitorObject.SetNamedValue(L"clients", rows);
        if (!DecodeControllerMonitor(200, winrt::to_string(monitorObject.Stringify())).hasMonitor) { throw std::runtime_error("client parse"); }
        for (int i = 0; i < 20; ++i) { rows.Append(row); }
        if (DecodeControllerMonitor(200, winrt::to_string(monitorObject.Stringify())).received) { throw std::runtime_error("client bound"); }
        const std::string requestId = NewControllerRequestId();
        if(!DecodeControllerControl(202,"{\"request_id\":\""+requestId+"\",\"status\":\"pending\"}").received || DecodeControllerControl(200,"{").received)
        {throw std::runtime_error("control response");}
        const std::string encoded = EncodeControllerApply(reply.state, reply.state.settings, requestId);
        const JsonObject object = JsonObject::Parse(winrt::to_hstring(encoded));
        if (winrt::to_string(object.GetNamedString(L"request_id")) != requestId) { throw std::runtime_error("request correlation"); }
        if (DecodeControllerReply(200, "{}", true).received) { throw std::runtime_error("malformed state"); }
        if (DecodeControllerReply(200, "{", false).received) { throw std::runtime_error("malformed ack"); }
        const ControllerReply rejected = DecodeControllerReply(409, R"({"error":"revision conflict"})", false);
        if (!rejected.received) { throw std::runtime_error("rejection parse"); }
        const ControllerReply recorded = DecodeControllerReply(503,
            "{\"error\":\"client queue full\",\"request_id\":\"" + requestId + "\",\"state\":" + state + "}", false);
        if (recorded.requestId != requestId) { throw std::runtime_error("rejection correlation"); }
        if (!recorded.hasState) { throw std::runtime_error("rejection state"); }
        std::cout << "Controller self-tests: endpoint, settings, JSON, request identity, rejection PASS\n";
        return 0;
    }
    catch (...)
    {
        std::cerr << "Controller self-tests FAILED\n";
        return 1;
    }
}

// GUI と同じ通信・直列化経路で実値を取得し、同じ値の要求と結果照会を検証する。
// 実行者が明示した試験用サーバーだけを対象にし、値の変更や終了は行わない。
int RunControllerApiCheck(const ControllerConnection& connection)
{
    const ControllerReply first = SendControllerRequest(connection, L"GET", L"/v1/state", {}, true);
    if (!first.hasState) { std::cerr << "Controller API state failed\n"; return 1; }
    const std::string id = NewControllerRequestId();
    const ControllerReply apply = SendControllerRequest(connection, L"POST", L"/v1/settings",
        EncodeControllerApply(first.state, first.state.settings, id), false);
    if (apply.result != "unchanged") { std::cerr << "Controller API unchanged failed\n"; return 1; }
    if (apply.requestId != id) { std::cerr << "Controller API correlation failed\n"; return 1; }
    const ControllerReply found = SendControllerRequest(connection, L"GET", std::wstring(L"/v1/requests/") + winrt::to_hstring(id).c_str(), {}, false);
    if (found.requestId != id) { std::cerr << "Controller API lookup failed\n"; return 1; }
    std::cout << "Controller API state/unchanged/lookup PASS revision=" << found.state.revision << '\n';
    return 0;
}
