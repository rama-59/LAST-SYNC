#include "AdminClient.h"
#include "AdminOperationsPanel.h"
#include "AdminChatPanel.h"
#include "ServerSelector.h"

#include "HKengine/08-Platform/WindowSystem.h"
#include "HKengine/02-Debug/DebugGuiSystem.h"
#include "HKengine/13-Render/RenderSystem.h"
#include "HKengine/99-ThirdParty/Include/imgui/imgui.h"
#include <winrt/base.h>

#include <chrono>
#include <algorithm>
#include <future>
#include <iostream>
#include <string>

namespace
{
// Launcher-supplied display metadata, never used for authentication or HTTP routing.
std::string ReadRemoteTarget()
{
    char value[256]{};
    const DWORD length = GetEnvironmentVariableA("HK_CONTROLLER_REMOTE_TARGET", value, sizeof(value));
    if (length == 0 || length >= sizeof(value)) { return {}; }
    const std::string target(value, length);
    if (target.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-@:") != std::string::npos) { return {}; }
    return target;
}

enum class ControllerOperation { Read, Apply, Lookup };

// UI の値はメインスレッドだけが所有する。HTTP 作業には要求のコピーだけを渡す。
struct ControllerPanel
{
    AdminOperationsPanel operations;
    AdminChatPanel chat;
    ServerSelector servers;
    ControllerMonitor monitor;
    bool hasMonitor = false, monitorCurrent = false, showAddresses = false, sortPing = false;
    bool hasOverview = false, overviewCurrent = false;
    int lobbyClients = 0, activeMatches = 0, maxMatches = 0;
    ControllerConnection connection;
    std::string remoteTarget;
    ControllerSnapshot actual;
    ControllerSnapshot replacement;
    ControllerSettings draft;
    std::uint64_t draftRevision = 0;
    bool hasActual = false;
    bool isConnected = false;
    bool isDirty = false;
    bool hasReplacement = false;
    bool busy = false;
    ControllerOperation operation = ControllerOperation::Read;
    std::future<ControllerReply> future;
    std::string pendingId;
    int lastHttpStatus = 0;
    std::chrono::steady_clock::time_point nextRefresh{};
    std::string status = "実値を取得してください。設定はファイルに保存しません。";

    // 現在の要求をコピーしてバックグラウンド通信を開始します。
    void Start(ControllerOperation next)
    {
        if (busy) { return; }
        try
        {
            std::wstring method = L"GET";
            std::wstring path = L"/v1/state";
            std::string body;
            if (next == ControllerOperation::Apply)
            {
                // 他のコントローラーによる変更を上書きしないよう、編集開始時の版で要求する。
                if (!pendingId.empty()) { return; }
                ControllerSnapshot expected = actual;
                expected.revision = draftRevision;
                pendingId = NewControllerRequestId();
                body = EncodeControllerApply(expected, draft, pendingId);
                method = L"POST";
                path = L"/v1/settings";
            }
            if (next == ControllerOperation::Lookup)
            {
                if (pendingId.empty()) { return; }
                path = std::wstring(L"/v1/requests/") + winrt::to_hstring(pendingId).c_str();
            }
            const ControllerConnection copiedConnection = connection;
            operation = next;
            future = std::async(std::launch::async, [copiedConnection, method, path, body, next]()
            {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                ControllerReply reply = SendControllerRequest(copiedConnection, method, path, body,
                                                               next == ControllerOperation::Read);
                if (next == ControllerOperation::Read)
                {
                    const auto overview = SendControllerRequest(copiedConnection, L"GET", L"/v1/overview", {}, false);
                    reply.hasOverview = overview.hasOverview;
                    reply.lobbyClients = overview.lobbyClients; reply.activeMatches = overview.activeMatches; reply.maxMatches = overview.maxMatches;
                }
                if (next == ControllerOperation::Read && reply.hasState)
                {
                    auto monitored = SendControllerRequest(copiedConnection, L"GET", L"/v1/clients", {}, false);
                    if (monitored.hasMonitor && monitored.monitor.instanceId == reply.state.instanceId)
                    { reply.hasMonitor = true; reply.monitor = std::move(monitored.monitor); }
                }
                winrt::uninit_apartment();
                return reply;
            });
            busy = true;
            status = "通信中。Go の応答が返るまで実値は変更しません。";
        }
        catch (...)
        {
            status = "要求を開始できません。実値と要求結果を確認してください。";
        }
    }

    // 編集の基準版を取得済みの実値へ戻します。
    void UseActualForDraft()
    {
        draft = actual.settings;
        draftRevision = actual.revision;
        isDirty = false;
    }

    // 起動世代の変更を検出し、古い編集を別サーバーへ送らないようにします。
    void AcceptState(const ControllerSnapshot& state)
    {
        if (hasActual)
        {
            if (actual.instanceId != state.instanceId)
            {
                // 同じポートでも再起動後は別の対象。古い編集中の値を自動送信しない。
                replacement = state;
                hasReplacement = true;
                isConnected = false;
                status = "対象の起動世代が変わりました。新しい実値を確認して受け入れてください。";
                return;
            }
        }
        actual = state;
        hasActual = true;
        isConnected = true;
        if (!isDirty) { UseActualForDraft(); }
    }

    // 完了済みfutureだけを読み、描画スレッドを通信待ちで止めません。
    void Poll()
    {
        if (!busy) { return; }
        if (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) { return; }
        busy = false;
        nextRefresh = std::chrono::steady_clock::now() + std::chrono::seconds{ 2 };
        ControllerReply reply;
        try { reply = future.get(); }
        catch (...) { reply.error = "通信処理が完了しませんでした。結果を確認してください。"; }
        lastHttpStatus = reply.httpStatus;
        if (operation == ControllerOperation::Read)
        {
            overviewCurrent = reply.hasOverview;
            if (reply.hasOverview)
            { hasOverview = true; lobbyClients = reply.lobbyClients; activeMatches = reply.activeMatches; maxMatches = reply.maxMatches; }
        }
        if (!reply.received)
        {
            monitorCurrent = false;
            isConnected = false;
            status = reply.error;
            return;
        }
        if (operation == ControllerOperation::Read)
        {
            monitorCurrent = reply.hasMonitor;
            if (reply.hasMonitor) { monitor = std::move(reply.monitor); hasMonitor = true; }
            if (!reply.hasState)
            {
                isConnected = false;
                status = "実値の取得に失敗: " + reply.error;
                return;
            }
            status = "実値を取得しました。編集値は未適用のまま保持します。";
            AcceptState(reply.state);
            return;
        }
        if (reply.httpStatus == 200)
        {
            if (reply.requestId != pendingId)
            {
                status = "別の要求への応答です。適用済みとは判断せず、結果を再確認してください。";
                return;
            }
            if (reply.state.instanceId != actual.instanceId)
            {
                AcceptState(reply.state);
                return;
            }
            actual = reply.state;
            hasActual = true;
            isConnected = true;
            pendingId.clear();
            UseActualForDraft();
            status = "Go 反映済み（" + reply.result + "）。クライアント全員の同時 Tick 適用を意味しません。";
            return;
        }
        isConnected = false;
        status = "HTTP " + std::to_string(reply.httpStatus) + ": " + reply.error;
        if (operation == ControllerOperation::Lookup)
        {
            // キュー受付後の拒否結果には同じ request_id と対象の状態が記録される。
            // 受付前の503/404/504と区別し、確認できた拒否をいつまでも結果不明にしない。
            if (reply.requestId == pendingId)
            {
                if (reply.hasState)
                {
                    if (reply.state.instanceId == actual.instanceId)
                    {
                        pendingId.clear();
                        if (reply.state.revision >= actual.revision) { AcceptState(reply.state); }
                        status += " / 記録済みの拒否を確認しました。実値を再取得して編集し直してください。";
                        return;
                    }
                }
            }
            // IDなし404は未記録・処理中・履歴外を区別できない。別要求の拒否も流用しない。
            status += " / 要求結果は未確定です。";
            return;
        }
        if (reply.hasState) { AcceptState(reply.state); }
        if (reply.httpStatus >= 400)
        {
            if (reply.httpStatus < 500)
            {
                pendingId.clear();
                status += " / 要求は拒否されました。実値を確認してください。";
            }
        }
        // サーバー内部失敗や応答期限切れは、適用前と断定せず request_id を保持する。
    }

    // 監視値を表示し、IPは明示的に選んだときだけ画面へ出します。コピー・ログ出力は行いません。
    void DrawMonitor()
    {
        ImGui::SeparatorText(monitorCurrent && isConnected ? "稼働監視" : "稼働監視（古い値 / 未確認）");
        if (hasOverview)
        { ImGui::Text("ロビーTCP接続 %d / 試合 %d / 枠 %d%s", lobbyClients, activeMatches, maxMatches, overviewCurrent ? "" : " (古い)"); }
        if (!hasMonitor) { ImGui::TextUnformatted("監視データ未取得"); return; }
        ImGui::Text("通信版 %d / %s / %zu 人 / 定員 %d", monitor.protocolVersion, monitor.phase.c_str(), monitor.clients.size(), monitor.capacity);
        ImGui::Text("試合経過 %.1f 秒 / 稼働 %.1f 秒", monitor.elapsedMs / 1000.0, monitor.uptimeMs / 1000.0);
        ImGui::TextWrapped("RTTはサーバーで測定したReliable ACKの往復時間です。リレー経由分を含みます。再送時は未計測、5秒以上前の標本は古い値です。");
        ImGui::Checkbox("接続元IPを表示（撮影時はOFF）", &showAddresses);
        ImGui::SameLine();
        ImGui::Checkbox("pingの大きい順（OFF: 名前順）", &sortPing);
        auto clients = monitor.clients;
        std::stable_sort(clients.begin(), clients.end(), [this](const auto& a, const auto& b)
        {
            if (!sortPing) { return a.name < b.name; }
            if (a.hasRtt != b.hasRtt) { return a.hasRtt; }
            return a.rttMs > b.rttMs;
        });
        if (ImGui::BeginTable("clients", 9, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX))
        {
            for (const char* heading : { "VM", "ID / player_id", "名前", "接続元", "RTT ms", "揺れ ms", "測定経過 s", "最終受信 ms", "接続秒" }) { ImGui::TableSetupColumn(heading); }
            ImGui::TableHeadersRow();
            for (const auto& client : clients)
            {
                ImGui::TableNextRow(); ImGui::TableNextColumn();
                ImGui::TextUnformatted(client.vmId.c_str());ImGui::TableNextColumn();
                ImGui::Text("%u / %s", client.clientId, client.playerId.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(client.name.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(showAddresses ? client.address.c_str() : "非表示");
                if (showAddresses) { ImGui::TextUnformatted(client.addressSource.c_str()); }
                ImGui::TableNextColumn();
                if (client.hasRtt)
                {
                    const ImVec4 color = client.rttAgeMs >= 5000 ? ImVec4(.6f,.6f,.6f,1) : client.rttMs < 60 ? ImVec4(.3f,1,.4f,1) : client.rttMs < 120 ? ImVec4(1,.9f,.2f,1) : ImVec4(1,.3f,.3f,1);
                    ImGui::TextColored(color, "%.1f%s", client.rttMs, client.rttAgeMs >= 5000 ? " (古い)" : "");
                }
                else { ImGui::TextUnformatted("未計測"); }
                ImGui::TableNextColumn(); if (client.hasRtt) { ImGui::Text("%.1f", client.jitterMs); } else { ImGui::TextUnformatted("--"); }
                ImGui::TableNextColumn(); if (client.hasRtt) { ImGui::Text("%.1f", client.rttAgeMs/1000.0); } else { ImGui::TextUnformatted("--"); }
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(client.lastReceiveMs));
                ImGui::TableNextColumn(); ImGui::Text("%.1f", client.connectedMs/1000.0);
            }
            ImGui::EndTable();
        }
    }

    // 接続・監視・設定の状態をメインスレッドだけで描画します。
    void Draw()
    {
        if (!busy)
        {
            if (std::chrono::steady_clock::now() >= nextRefresh)
            {
                Start(pendingId.empty() ? ControllerOperation::Read : ControllerOperation::Lookup);
            }
        }
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("サーバー情報##GoBattleController", nullptr,
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
        ImGui::TextUnformatted("HKFrameWorkV2 - Go サーバーコントローラー（ローカル / SSH転送）");
        if (!remoteTarget.empty())
        {
            ImGui::Text("リモート接続先（起動時の指定）: %s", remoteTarget.c_str());
            ImGui::Text("SSHトンネル入口（このPC）: %s", connection.endpoint.c_str());
            ImGui::TextWrapped("127.0.0.1はこのPC上のトンネル入口で、Ubuntuのアドレスではありません。接続先の表示だけでは接続成功を意味しません。");
        }
        else
        {
            ImGui::Text("通信入口: %s", connection.endpoint.c_str());
            ImGui::TextWrapped("ローカル接続またはSSHトンネルです。起動元からリモート接続先情報が渡されていません。");
        }
        ImGui::TextUnformatted(overviewCurrent ? "管理API：認証済みの応答を確認" : "管理API：未確認／古い状態");
        ImGui::TextUnformatted(isConnected ? "戦闘サーバー：選択中の実値を確認" : "戦闘サーバー：未確認（接続を確認、または稼働中の試合を選択）");
        ImGui::TextWrapped("この窓は戦闘処理を持ちません。閉じてもサーバーは継続します。変更は稼働中だけで、JSON には保存しません。");
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("実値を取得 / 再接続")) { Start(ControllerOperation::Read); }
        ImGui::SameLine();
        if (busy)
        {
            ImGui::TextUnformatted("接続中 / 再接続中");
        }
        else if (lastHttpStatus == 401)
        {
            ImGui::TextUnformatted("認証失敗");
        }
        else if (overviewCurrent && !isConnected)
        {
            ImGui::TextUnformatted("管理API接続済み／戦闘サーバーの実値は未確認");
        }
        else if (isConnected)
        {
            ImGui::TextUnformatted("接続済み");
        }
        else
        {
            ImGui::TextUnformatted("未接続 / 実値未確認");
        }
        ImGui::EndDisabled();
        ImGui::TextWrapped("%s", status.c_str());

        if (hasReplacement)
        {
            ImGui::SeparatorText("別の起動世代を検出");
            ImGui::Text("新しい対象: %s / %s", replacement.instanceId.c_str(), replacement.udp.c_str());
            ImGui::BeginDisabled(busy);
            if (ImGui::Button("新しい対象の実値を受け入れる（古い編集と要求を破棄）"))
            {
                actual = replacement;
                hasReplacement = false;
                hasActual = true;
                isConnected = true;
                pendingId.clear();
                UseActualForDraft();
                status = "新しい対象を選択しました。必要な値を改めて編集してください。";
            }
            ImGui::EndDisabled();
        }

        if (hasActual)
        {
            ImGui::SeparatorText(isConnected ? "Go から取得した実値" : "古い値（接続未確認）");
            ImGui::Text("対象: %s", actual.instanceId.c_str());
            ImGui::Text("動作: %s / UDP: %s / 接続人数: %d", actual.mode.c_str(), actual.udp.c_str(), actual.connectedClients);
            ImGui::Text("Map 指紋: %s", actual.mapFingerprint.c_str());
            ImGui::Text("Revision: %llu / 通知 Revision: %u / 適用 Tick: %u",
                        static_cast<unsigned long long>(actual.revision), actual.networkRevision, actual.appliedTick);
            ImGui::Text("配信 %d Tick / 補間 %d ms / 補正 %.3f units/s / 巻戻し %d ms / 警告 %d ms",
                        actual.settings.snapshotIntervalTicks, actual.settings.remoteInterpolationDelayMs,
                        actual.settings.remoteCorrectionSpeed, actual.settings.maxRewindMs,
                        actual.settings.rewindWarningToleranceMs);
        }

        if(servers.Draw(connection,!busy&&!isDirty&&pendingId.empty()))
        {hasActual=false;hasReplacement=false;isConnected=false;hasMonitor=false;monitorCurrent=false;nextRefresh={};}
        DrawMonitor();
        operations.Draw(connection);
        chat.Draw(connection);
        ImGui::SeparatorText("編集値（適用を押すまで送信しません）");
        bool disableEdit = busy;
        if (!hasActual) { disableEdit = true; }
        if (hasReplacement) { disableEdit = true; }
        if (!pendingId.empty()) { disableEdit = true; }
        ImGui::BeginDisabled(disableEdit);
        bool edited = false;
        edited |= ImGui::InputInt("スナップショット間隔（Tick）", &draft.snapshotIntervalTicks);
        edited |= ImGui::InputInt("リモート補間遅延（ms）", &draft.remoteInterpolationDelayMs);
        edited |= ImGui::InputFloat("リモート補正速度（units/s）", &draft.remoteCorrectionSpeed, 0.1f, 1.0f, "%.3f");
        edited |= ImGui::InputInt("最大巻き戻し（ms）", &draft.maxRewindMs);
        edited |= ImGui::InputInt("巻き戻し警告許容差（ms）", &draft.rewindWarningToleranceMs);
        if (edited) { isDirty = draft != actual.settings; }
        ImGui::TextWrapped("範囲: 配信 1～60、補間 0～1000、補正 0～10、巻戻し 0～500、警告 0～1000。警告は命中範囲を広げません。");
        if (ImGui::Button("取得した実値を編集欄へ戻す")) { UseActualForDraft(); }
        ImGui::SameLine();
        bool disableApply = !isConnected;
        if (!ValidateControllerSettings(draft)) { disableApply = true; }
        if (draftRevision != actual.revision) { disableApply = true; }
        ImGui::BeginDisabled(disableApply);
        if (ImGui::Button("5 項目を適用")) { Start(ControllerOperation::Apply); }
        ImGui::EndDisabled();
        if (draftRevision != actual.revision)
        {
            ImGui::TextWrapped("編集の基準版が古くなりました。実値を編集欄へ戻してから編集し直してください。");
        }
        ImGui::EndDisabled();

        if (!pendingId.empty())
        {
            ImGui::SeparatorText("送信した要求の結果確認");
            ImGui::Text("Request ID: %s", pendingId.c_str());
            ImGui::BeginDisabled(busy);
            if (ImGui::Button("要求の結果を確認")) { Start(ControllerOperation::Lookup); }
            if (ImGui::Button("結果不明を承知して実値を再取得（要求を自動再送しない）"))
            {
                pendingId.clear();
                isConnected = false;
                Start(ControllerOperation::Read);
            }
            ImGui::EndDisabled();
        }
        ImGui::End();
    }
};

// 実際の UI が使う Poll に確定済み応答を渡し、通信結果と編集中の値の混同を防ぐ。
void DeliverPanelTestReply(ControllerPanel& panel, ControllerOperation operation, ControllerReply reply)
{
    std::promise<ControllerReply> response;
    panel.future = response.get_future();
    panel.operation = operation;
    panel.busy = true;
    response.set_value(reply);
    panel.Poll();
}

int RunPanelSelfTests()
{
    ControllerPanel panel;
    // A valid host overview alone must not claim a selected battle is connected.
    ControllerReply hostOnly;
    hostOnly.received = true;
    hostOnly.httpStatus = 404;
    hostOnly.hasOverview = true;
    DeliverPanelTestReply(panel, ControllerOperation::Read, hostOnly);
    if (!panel.overviewCurrent || panel.isConnected) { return 1; }
    ControllerReply unauthorized;
    unauthorized.received = true;
    unauthorized.httpStatus = 401;
    DeliverPanelTestReply(panel, ControllerOperation::Read, unauthorized);
    if (panel.overviewCurrent || panel.isConnected) { return 1; }
    ControllerSnapshot state;
    state.instanceId = "0123456789abcdef0123456789abcdef";
    state.revision = 1;
    ControllerReply reply;
    reply.received = true;
    reply.httpStatus = 200;
    reply.hasState = true;
    reply.state = state;
    DeliverPanelTestReply(panel, ControllerOperation::Read, reply);
    if (!panel.isConnected) { return 1; }
    panel.draft.maxRewindMs = 300;
    panel.isDirty = true;
    reply.state.revision = 2;
    DeliverPanelTestReply(panel, ControllerOperation::Read, reply);
    if (panel.draft.maxRewindMs != 300) { return 1; }
    if (panel.draftRevision != 1) { return 1; }
    if (panel.actual.revision != 2) { return 1; }
    panel.pendingId = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    ControllerReply unknown;
    DeliverPanelTestReply(panel, ControllerOperation::Apply, unknown);
    if (panel.pendingId.empty()) { return 1; }
    if (panel.isConnected) { return 1; }
    unknown.received = true;
    panel.isConnected = true;
    unknown.httpStatus = 404;
    DeliverPanelTestReply(panel, ControllerOperation::Lookup, unknown);
    if (panel.isConnected) { return 1; }
    if (panel.pendingId.empty()) { return 1; }
    reply.requestId = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    DeliverPanelTestReply(panel, ControllerOperation::Lookup, reply);
    if (panel.pendingId.empty()) { return 1; }
    reply.requestId = panel.pendingId;
    reply.state.settings.maxRewindMs = 300;
    reply.result = "applied";
    DeliverPanelTestReply(panel, ControllerOperation::Lookup, reply);
    if (!panel.pendingId.empty()) { return 1; }
    if (panel.draft != panel.actual.settings) { return 1; }
    reply.state.instanceId = "ffffffffffffffffffffffffffffffff";
    DeliverPanelTestReply(panel, ControllerOperation::Read, reply);
    if (!panel.hasReplacement) { return 1; }
    if (panel.isConnected) { return 1; }
    if (panel.actual.instanceId != state.instanceId) { return 1; }
    // 記録済み拒否だけを確定扱いする。503でも要求IDとinstanceが一致すれば拒否確定。
    panel.hasReplacement = false;
    for (const unsigned long code : {400UL, 409UL, 503UL})
    {
        panel.pendingId = "cccccccccccccccccccccccccccccccc";
        reply.httpStatus = code;
        reply.requestId = "dddddddddddddddddddddddddddddddd";
        reply.state = panel.actual;
        DeliverPanelTestReply(panel, ControllerOperation::Lookup, reply);
        if (panel.pendingId.empty()) { return 1; }
        reply.requestId = panel.pendingId;
        reply.state.instanceId = "ffffffffffffffffffffffffffffffff";
        DeliverPanelTestReply(panel, ControllerOperation::Lookup, reply);
        if (panel.pendingId.empty()) { return 1; }
        reply.state = panel.actual;
        DeliverPanelTestReply(panel, ControllerOperation::Lookup, reply);
        if (!panel.pendingId.empty()) { return 1; }
    }
    std::cout << "Controller rejection lookup tests: recorded 400/409/503, mismatched ID/instance PASS\n";
    std::cout << "Controller panel tests: draft preservation, conflict revision, unknown/404, request ID, applied state, instance change PASS\n";
    AdminOperationsPanel control;
    control.pending="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    // 期限切れと照会404は未確定のまま、同一IDの終端結果だけを確定します。
    const auto deliver=[&](ControllerReply value){std::promise<ControllerReply> promise;control.future=promise.get_future();control.busy=true;promise.set_value(value);control.Poll();};
    deliver({});if(control.pending.empty()){return 1;}
    ControllerReply notFound;notFound.received=true;notFound.httpStatus=404;deliver(notFound);if(control.pending.empty()){return 1;}
    for(const std::string status:{"pending","unknown"})
    {ControllerReply value;value.received=true;value.requestId=control.pending;value.result=status;deliver(value);if(control.pending.empty()){return 1;}}
    ControllerReply applied;applied.received=true;applied.requestId=control.pending;applied.result="applied";deliver(applied);if(!control.pending.empty()){return 1;}
    control.pending="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";ControllerReply rejected;rejected.received=true;rejected.httpStatus=503;rejected.requestId=control.pending;rejected.result="rejected";deliver(rejected);if(!control.pending.empty()){return 1;}
    control.pending="cccccccccccccccccccccccccccccccc";control.posted=true;rejected.requestId.clear();deliver(rejected);if(!control.pending.empty()){return 1;}
    std::cout << "Controller operation tests: unknown/404/pending preserved, matching terminal result PASS\n";
    AdminChatPanel chat;
    const auto deliverChat=[&](std::string json){std::promise<ControllerReply> promise;chat.future=promise.get_future();chat.busy=true;ControllerReply value;value.received=true;value.httpStatus=200;value.adminJson=json;promise.set_value(value);chat.Poll();};
    deliverChat(R"({"messages":[{"message_id":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","player_id":"1","name":"Synthetic","text":"%s\nnot a format","unix_seconds":0}],"next_after":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","has_more":false,"bytes":100,"maximum_bytes":200})");
    if(!chat.current||chat.rows.size()!=1||chat.rows[0].time!="1970-01-01 09:00:00 JST"||chat.rows[0].text.find('\n')!=std::string::npos){return 1;}
    deliverChat("{}");if(chat.current||chat.rows.size()!=1){return 1;}
    std::cout << "Controller chat tests: JST, untrusted text, invalid page preserves previous rows PASS\n";
    ServerSelector selector;
    const auto deliverServers=[&](std::string json){std::promise<ControllerReply> promise;selector.future=promise.get_future();selector.busy=true;ControllerReply value;value.received=true;value.httpStatus=200;value.adminJson=json;promise.set_value(value);selector.Poll(ControllerConnection{});};
    deliverServers(R"({"servers":[{"vm_id":"local-1","match_id":"match-1","power_state":"running","match_phase":"running","last_error":"","players":3,"public_port":55001}]})");
    if(!selector.current||selector.rows.size()!=1||selector.rows[0].vm!="local-1"){return 1;}
    deliverServers(R"({"servers":[{"vm_id":"bad","match_id":"bad","power_state":"running","match_phase":"running","last_error":"","players":1e100,"public_port":55001}]})");
    if(selector.current||selector.rows.size()!=1||selector.rows[0].vm!="local-1"){return 1;}
    std::cout << "Controller VM selector tests: scoped identity, bounded counts, stale data preserved PASS\n";
    return 0;
}
}

int main(int argc, char** argv)
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    if (argc == 2)
    {
        if (std::string(argv[1]) == "--self-test")
        {
            if (RunControllerSelfTests() != 0) { return 1; }
            return RunPanelSelfTests();
        }
    }
    ControllerPanel panel;
    panel.remoteTarget = ReadRemoteTarget();
    if (!LoadControllerConnection(panel.connection, panel.status))
    {
        std::cerr << "Controller needs its development launcher environment.\n";
        if (argc == 1) { MessageBoxW(nullptr, winrt::to_hstring(panel.status).c_str(), L"GoBattle Controller", MB_ICONERROR); }
        return 1;
    }
    if (argc == 2)
    {
        if (std::string(argv[1]) == "--check-api") { return RunControllerApiCheck(panel.connection); }
    }
    if (argc != 1) { std::cerr << "Unknown controller option.\n"; return 1; }

    WindowSystem window;
    RenderSystem renderer;
    DebugGuiSystem gui;
    WindowCreateDesc description;
    description.m_title = L"HKFrameWorkV2 - GoBattle Controller";
    description.m_width = 1080;
    description.m_height = 900;
    if (!window.Initialize(description)) { return 1; }
    window.SetMessageHandler(DebugGuiSystem::ProcessWindowMessage);
    if (!renderer.Initialize(window.GetNativeHandle(), window.GetClientWidth(), window.GetClientHeight())) { return 1; }
    if (!gui.Initialize(window.GetNativeHandle())) { return 1; }
    // 管理画面は一つの窓で完結させる。旧サーバー UI の見た目と既存フォントを使う。
    ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
    panel.Start(ControllerOperation::Read);
    while (window.ProcessMessages())
    {
        panel.Poll();
        if (renderer.BeginFrame(window.GetClientWidth(), window.GetClientHeight()))
        {
            renderer.ResolveSceneToBackBuffer();
            gui.BeginFrame(false);
            panel.Draw();
            gui.EndFrame();
            renderer.EndFrame();
        }
        // 管理画面だけで CPU/GPU を常時使い切らない。通信は別作業で待つ。
        if (IsIconic(window.GetNativeHandle()))
        {
            Sleep(100);
        }
        else
        {
            Sleep(16);
        }
    }
    window.SetMessageHandler(nullptr);
    gui.Shutdown();
    renderer.Shutdown();
    window.Shutdown();
    // future の終了待ちは WinHTTP の期限で有限。サーバー停止要求は送信しない。
    return 0;
}
