#pragma once
#include "AdminClient.h"
#include "HKengine/99-ThirdParty/Include/imgui/imgui.h"
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <future>
#include <chrono>
#include <cmath>

// ホスト操作専用の非同期状態。設定変更のrequest_idやworker stateと混同しません。
struct AdminOperationsPanel
{
    struct Target {std::string player,match,name,phase;int count=0;std::string vm;};
    std::vector<Target> players,matches;
    std::string instance,selectedInstance,pending,status="ホストの操作対象を取得してください。";
    Target selected;
    bool cancelMatch=false,busy=false,current=false,posted=false;
    char reason[257]{};
    std::future<ControllerReply> future;
    std::chrono::steady_clock::time_point next{};
    // In: コピー済み接続、要求パスとJSON。UIスレッド外でHTTPを実行します。
    void Start(ControllerConnection connection,std::wstring path,std::string body={})
    {
        if(busy){return;}busy=true;posted=!body.empty();
        future=std::async(std::launch::async,[connection,path,body](){winrt::init_apartment(winrt::apartment_type::multi_threaded);auto reply=SendControllerRequest(connection,body.empty()?L"GET":L"POST",path,body,false);winrt::uninit_apartment();return reply;});
    }
    // JSON文字列を表示専用へ変換し、制御文字を除去します。
    static std::string Text(const winrt::Windows::Data::Json::JsonObject& object,const wchar_t* key)
    {auto text=winrt::to_string(object.GetNamedString(key));if(text.size()>256){throw std::runtime_error("roster text");}for(char& c:text){if(static_cast<unsigned char>(c)<32||c==127){c=' ';}}return text;}
    // JSON数値を整数の表示範囲へ限定し、巨大値・非整数の変換を拒否します。
    static int Count(const winrt::Windows::Data::Json::JsonObject& object,const wchar_t* key,int maximum)
    {const auto value=object.GetNamedNumber(key);if(!std::isfinite(value)||value<0||value>maximum||std::floor(value)!=value){throw std::runtime_error("admin count");}return static_cast<int>(value);}
    // 完了済み応答だけを読み、結果不明ではIDを保持して照会を続けます。
    void Poll()
    {
        if(!busy||future.wait_for(std::chrono::seconds(0))!=std::future_status::ready){return;}
        busy=false;next=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        try
        {
            auto reply=future.get();current=false;
            if(!reply.received){status="通信断。操作結果を同じIDで確認します。";return;}
            if(!pending.empty())
            {
                if(reply.requestId!=pending){status="結果未確認: "+reply.error;if(posted&&reply.requestId.empty()&&((reply.httpStatus>=400&&reply.httpStatus<500)||reply.httpStatus==503)){pending.clear();status="受付前に拒否: "+reply.error;}return;}
                status=reply.result+" "+reply.error;
                if(reply.result=="applied"||reply.result=="rejected"||reply.result=="failed"){pending.clear();}
                return;
            }
            if(reply.httpStatus!=200){status=reply.error;return;}
            const auto object=winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(reply.adminJson));
            auto people=object.GetNamedArray(L"players"),games=object.GetNamedArray(L"matches");
            if(people.Size()>256||games.Size()>256){throw std::runtime_error("roster bound");}
            std::vector<Target> newPlayers,newMatches;
            for(const auto& value:people){auto row=value.GetObject();newPlayers.push_back({Text(row,L"player_id"),Text(row,L"match_id"),Text(row,L"name"),Text(row,L"phase"),0,Text(row,L"vm_id")});}
            for(const auto& value:games){auto row=value.GetObject();newMatches.push_back({{},Text(row,L"match_id"),{},Text(row,L"phase"),Count(row,L"players",1000000),Text(row,L"vm_id")});}
            instance=Text(object,L"lobby_instance_id");players=std::move(newPlayers);matches=std::move(newMatches);current=true;
            status=object.GetNamedBoolean(L"truncated",false)?"操作対象は先頭256件です。":"対象を取得しました。";
        }
        catch(...){current=false;status="操作対象の応答を検証できません。";}
    }
    // 確認した対象IDを固定して要求を作り、応答期限切れ時にも新しいIDで再送しません。
    void Apply(const ControllerConnection& connection)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject object;pending=NewControllerRequestId();
        for(const auto& pair:std::initializer_list<std::pair<const wchar_t*,std::string>>{{L"request_id",pending},{L"lobby_instance_id",selectedInstance},{L"vm_id",selected.vm},{L"match_id",selected.match},{L"player_id",selected.player},{L"reason",reason}})
        {object.SetNamedValue(pair.first,JsonValue::CreateStringValue(winrt::to_hstring(pair.second)));}
        Start(connection,cancelMatch?L"/v1/match/cancel":L"/v1/kick",winrt::to_string(object.Stringify()));current=false;
    }
    // 対象の名前を書式として解釈せず、すべての中止に試合IDと人数の確認を要求します。
    void Draw(const ControllerConnection& connection)
    {
        Poll();
        if(!busy&&std::chrono::steady_clock::now()>=next)
        {Start(connection,pending.empty()?L"/v1/roster":std::wstring(L"/v1/operations/")+winrt::to_hstring(pending).c_str());}
        if(!ImGui::CollapsingHeader("キック・試合中止（ホスト管理）")){return;}
        ImGui::TextUnformatted(status.c_str());
        if(!pending.empty()){ImGui::Text("照会中 ID: %s",pending.c_str());}
        ImGui::BeginDisabled(busy||!current||!pending.empty());
        ImGui::InputText("理由（任意）",reason,sizeof(reason));
        for(const auto& row:players)
        {
            if(!connection.vmId.empty()&&!row.vm.empty()&&row.vm!=connection.vmId){continue;}
            ImGui::PushID(row.player.c_str());ImGui::Text("%s / %s / %s",row.player.c_str(),row.name.c_str(),row.phase.c_str());ImGui::SameLine();
            if(ImGui::Button("キック")){selected=row;selectedInstance=instance;cancelMatch=false;}ImGui::PopID();
        }
        for(const auto& row:matches)
        {if(!connection.vmId.empty()&&row.vm!=connection.vmId){continue;}ImGui::PushID(row.match.c_str());ImGui::Text("%s / %s / %s / %d 人",row.vm.c_str(),row.match.c_str(),row.phase.c_str(),row.count);ImGui::SameLine();if(ImGui::Button("試合中止")){selected=row;selectedInstance=instance;cancelMatch=true;}ImGui::PopID();}
        ImGui::EndDisabled();
        // Popupは行のIDスタック外で開くため、対象確定を別のフラグで保持します。
        if(!selected.match.empty()&&cancelMatch&&!ImGui::IsPopupOpen("管理操作の確認")){ImGui::OpenPopup("管理操作の確認");}
        if(!selected.player.empty()&&!cancelMatch&&!ImGui::IsPopupOpen("管理操作の確認")){ImGui::OpenPopup("管理操作の確認");}
        if(ImGui::BeginPopupModal("管理操作の確認",nullptr,ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::Text("VM: %s / 試合: %s / 人数: %d / player_id: %s",selected.vm.c_str(),selected.match.c_str(),selected.count,selected.player.c_str());
            ImGui::TextUnformatted(cancelMatch?"この試合を中止して参加者をロビーへ戻します。":"この接続を切断し、入場券を失効します。BANではありません。");
            ImGui::BeginDisabled(busy||!pending.empty()||!current);
            if(ImGui::Button("実行")){Apply(connection);selected={};ImGui::CloseCurrentPopup();}ImGui::EndDisabled();ImGui::SameLine();
            if(ImGui::Button("戻る")){selected={};ImGui::CloseCurrentPopup();}ImGui::EndPopup();
        }
    }
};
