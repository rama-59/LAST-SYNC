#pragma once
#include "AdminOperationsPanel.h"

// VM一覧の更新は設定変更と分離し、選択した試合を自動で別試合へ切り替えません。
struct ServerSelector
{
    struct Row{std::string vm,match,power,phase,error;int players=0,port=0;};
    std::vector<Row> rows;
    bool busy=false,current=false;
    std::future<ControllerReply> future;
    std::chrono::steady_clock::time_point next{};
    // 保存済みVM監視だけを取得し、SSHや電源操作を要求しません。
    void Poll(const ControllerConnection& connection)
    {
        if(busy&&future.wait_for(std::chrono::seconds(0))==std::future_status::ready)
        {
            busy=false;current=false;next=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            try
            {
                auto reply=future.get();if(reply.received&&reply.httpStatus==200)
                {
                    auto object=winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(reply.adminJson));auto list=object.GetNamedArray(L"servers");if(list.Size()>256){throw std::runtime_error("server limit");}
                    std::vector<Row> updated;
                    for(const auto& value:list){auto item=value.GetObject();updated.push_back({AdminOperationsPanel::Text(item,L"vm_id"),AdminOperationsPanel::Text(item,L"match_id"),AdminOperationsPanel::Text(item,L"power_state"),AdminOperationsPanel::Text(item,L"match_phase"),AdminOperationsPanel::Text(item,L"last_error"),AdminOperationsPanel::Count(item,L"players",1000000),AdminOperationsPanel::Count(item,L"public_port",65535)});}
                    rows=std::move(updated);current=true;
                }
            }catch(...){current=false;}
        }
        if(!busy&&std::chrono::steady_clock::now()>=next)
        {busy=true;future=std::async(std::launch::async,[connection](){winrt::init_apartment(winrt::apartment_type::multi_threaded);auto result=SendControllerRequest(connection,L"GET",L"/v1/servers",{},false);winrt::uninit_apartment();return result;});}
    }
    // In/Out: 接続先選択。未確定要求や編集中の値がある場合は切替を禁止します。
    bool Draw(ControllerConnection& connection,bool enabled)
    {
        Poll(connection);bool changed=false;
        if(!ImGui::CollapsingHeader("VM一覧・対象選択",ImGuiTreeNodeFlags_DefaultOpen)){return false;}
        ImGui::TextUnformatted("電源は最後に確認した状態です。外部操作は即時反映されません。");
        if(!current){ImGui::TextUnformatted("一覧は古い値 / 未確認です。");}
        ImGui::BeginDisabled(!enabled||!current);
        if(ImGui::Button("単一対象の自動選択へ")){connection.vmId.clear();connection.matchId.clear();changed=true;}
        for(const auto& row:rows)
        {
            ImGui::PushID(row.vm.c_str());ImGui::Text("%s / UDP %d / %s / %s / %d 人",row.vm.c_str(),row.port,row.power.c_str(),row.phase.c_str(),row.players);ImGui::TextUnformatted(row.error.c_str());ImGui::SameLine();
            if(ImGui::Button("選択")){connection.vmId=row.vm;connection.matchId=row.match;changed=true;}ImGui::PopID();
        }
        ImGui::EndDisabled();ImGui::Text("選択VM: %s / 試合: %s",connection.vmId.c_str(),connection.matchId.c_str());return changed;
    }
};
