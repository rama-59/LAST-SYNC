#pragma once
#include "AdminClient.h"
#include "HKengine/99-ThirdParty/Include/imgui/imgui.h"
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <future>
#include <chrono>
#include <ctime>
#include <cmath>
#include <algorithm>

// チャット本文は表示中の最大200件だけ保持します。ログ出力やコピー機能は設けません。
struct AdminChatPanel
{
    struct Row{std::string id,player,name,text,time;};
    std::vector<Row> rows;
    std::string after,status="先頭から履歴を取得します。";
    char filter[129]{};
    bool busy=false,hasMore=false,autoRefresh=true,append=false,current=false;
    double bytes=0,maximum=1;
    std::future<ControllerReply> future;
    std::chrono::steady_clock::time_point next{};
    // 表示文字をデータとして扱い、制御文字とDELを空白へ置き換えます。
    static std::string SafeText(const winrt::Windows::Data::Json::JsonObject& object,const wchar_t* key,std::size_t limit)
    {auto value=winrt::to_string(object.GetNamedString(key));if(value.size()>limit){throw std::runtime_error("chat text bound");}for(char& c:value){if(static_cast<unsigned char>(c)<32||c==127){c=' ';}}return value;}
    // 指定IDの後から少数件だけ取得し、描画スレッドでは待ちません。
    void Start(ControllerConnection connection,bool isAppend,bool fromStart=false)
    {
        if(busy){return;}append=isAppend;busy=true;
        const std::wstring path=L"/v1/chat?limit=32&after="+std::wstring(winrt::to_hstring(fromStart?std::string{}:after));
        future=std::async(std::launch::async,[connection,path](){winrt::init_apartment(winrt::apartment_type::multi_threaded);auto reply=SendControllerRequest(connection,L"GET",path,{},false);winrt::uninit_apartment();return reply;});
    }
    // ページ全体を検証してから入れ替え、失敗時には古い表示とカーソルを保持します。
    void Poll()
    {
        if(!busy||future.wait_for(std::chrono::seconds(0))!=std::future_status::ready){return;}busy=false;next=std::chrono::steady_clock::now()+std::chrono::seconds(3);current=false;
        try
        {
            auto reply=future.get();if(!reply.received||reply.httpStatus!=200){status="履歴を取得できません（古い表示）。";return;}
            auto object=winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(reply.adminJson));auto messages=object.GetNamedArray(L"messages");if(messages.Size()>32){throw std::runtime_error("chat page bound");}
            std::vector<Row> incoming;
            for(const auto& value:messages)
            {
                auto item=value.GetObject();auto seconds=item.GetNamedNumber(L"unix_seconds");if(!std::isfinite(seconds)||seconds<0||seconds>4102444800.0||std::floor(seconds)!=seconds){throw std::runtime_error("chat time");}
                std::time_t time=static_cast<std::time_t>(seconds)+9*3600;std::tm utc{};if(gmtime_s(&utc,&time)!=0){throw std::runtime_error("chat time range");}char text[40]{};std::strftime(text,sizeof(text),"%Y-%m-%d %H:%M:%S JST",&utc);
                incoming.push_back({SafeText(item,L"message_id",32),SafeText(item,L"player_id",64),SafeText(item,L"name",64),SafeText(item,L"text",512),text});
            }
            auto cursor=SafeText(object,L"next_after",32);if(!cursor.empty()&&(cursor.size()!=32||cursor.find_first_not_of("0123456789abcdef")!=std::string::npos)){throw std::runtime_error("chat cursor");}
            const auto size=object.GetNamedNumber(L"bytes"),cap=object.GetNamedNumber(L"maximum_bytes");if(!std::isfinite(size)||!std::isfinite(cap)||size<0||cap<=0||size>cap){throw std::runtime_error("chat capacity");}
            const bool more=object.GetNamedBoolean(L"has_more");
            if(!append){rows.clear();}rows.insert(rows.end(),incoming.begin(),incoming.end());if(rows.size()>200){rows.erase(rows.begin(),rows.end()-200);}
            after=cursor;hasMore=more;bytes=size;maximum=cap;current=true;status=hasMore?"次のページがあります。":"最新位置です。新着を3秒ごとに確認します。";
        }
        catch(...){status="履歴の形式を確認できません（古い表示）。";}
    }
    // 名前/player_idの絞込みは表示中のページに適用し、本文を書式文字列として実行しません。
    void Draw(const ControllerConnection& connection)
    {
        Poll();if(!ImGui::CollapsingHeader("ロビーチャット履歴（管理者専用）")){return;}
        if(autoRefresh&&!busy&&!hasMore&&std::chrono::steady_clock::now()>=next){Start(connection,true);}
        ImGui::TextUnformatted(status.c_str());ImGui::Text("保存量 %.1f%% (%.1f / %.1f MiB)%s",100*bytes/maximum,bytes/1048576,maximum/1048576,current?"":" / 古い値");
        if(bytes>=maximum*.9){ImGui::TextColored(ImVec4(1,.6f,.2f,1),"容量警告: 上限でチャット保存が停止します。運用者による手動退避が必要です。");}
        ImGui::Checkbox("新着を自動更新",&autoRefresh);ImGui::SameLine();ImGui::TextUnformatted("一括コピーは無効");
        ImGui::InputText("名前 / player_id（表示中のページ）",filter,sizeof(filter));
        ImGui::BeginDisabled(busy);if(ImGui::Button("先頭から")){Start(connection,false,true);}ImGui::SameLine();if(ImGui::Button("次のページ / 新着")){Start(connection,true);}ImGui::EndDisabled();
        if(ImGui::BeginTable("chat-history",4,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg))
        {
            for(const char* title:{"時刻","player_id","名前","本文"}){ImGui::TableSetupColumn(title);}ImGui::TableHeadersRow();
            for(const auto& row:rows){if(filter[0]&&row.name.find(filter)==std::string::npos&&row.player.find(filter)==std::string::npos){continue;}ImGui::TableNextRow();for(const auto* value:{&row.time,&row.player,&row.name,&row.text}){ImGui::TableNextColumn();ImGui::TextUnformatted(value->c_str());}}
            ImGui::EndTable();
        }
    }
};
