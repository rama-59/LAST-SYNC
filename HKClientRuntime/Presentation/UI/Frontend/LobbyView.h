#pragma once

#include <array>
#include <string>
#include "HKClientRuntime/Network/Lobby/LobbyClient.h"

// 描画と入力結果だけを担当する。ソケット・Ready・人数・ID・戦闘接続は所有しない。
// Resultを受け取るClientRuntimeが、通信の要求とシーン遷移を実行する。
class LobbyView final
{
public:
    enum class ACTION
    {
        NONE,
        BACK,
        SETTINGS,
        READY,
        CANCEL,
        RECONNECT
    };

    struct Result
    {
        ACTION action = ACTION::NONE;
        std::string chat;
        std::uint8_t matchMode = 0;
    };

    // 現在のロビー状態と選択済みルールを表示し、操作結果を返します。
    Result Draw(const LobbyClient::State& _state, const std::string& _status, bool _isPending, bool _isConnectingBattle,
                bool _isLoading);

    // 通信キューが受け付けた場合だけ、Runtimeから入力欄のクリアを通知する。
    void ConfirmChatSubmitted();

private:
    // 入力途中の本文と表示追従情報だけを保持し、サーバー確定状態と混在させない。
    std::array<char, 513> chatInput{};
    std::uint32_t lastChatTime = 0;
    std::size_t lastChatCount = 0;
    std::uint32_t lastChatRejectionCount = 0;
    std::string connectionId;
    int selectedMatchMode = 0;
};
