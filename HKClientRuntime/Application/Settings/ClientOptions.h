#pragma once
#include <array>
#include <string>

// 対戦操作の主キーと従来の予備キーを同じ規則で扱います。保存には並び順に依存しない名前を使います。
struct ClientKeys
{
    enum Action
    {
        Forward, Backward, Left, Right, Jump, Crouch, Sprint, Fire, Aim, Reload,
        Scoreboard, Map, ForwardAlt, BackwardAlt, LeftAlt, RightAlt, Count
    };
    struct Binding
    {
        const char* name;
        const char* label;
        int initial;
    };
    static const std::array<Binding, Count> bindings;
    std::array<int, Count> keys{};

    // 既定のキー配置で初期化します。
    ClientKeys();
    // 操作に対応する仮想キーを返します。
    int operator[](Action action) const { return keys[action]; }
    // 対応するキーの表示名を返し、予約キーや未対応キーなら空にします。
    static std::string Label(int key);
    // 既に使われているキーは元の割り当てと交換します。
    bool Assign(Action action, int key);
    // 予約キーや重複が保存値に含まれていないか確認します。
    bool IsValid() const;
    // キー配置が同じかを比較します。
    bool operator==(const ClientKeys&) const = default;
};

/**
 * @brief プレイヤーごとに変更できるクライアントの個人設定です。
 * @note 接続先などの共有設定(ClientSettings)とは別ファイルに保存し、Gitでは管理しません。
 */
struct ClientOptions
{
    static constexpr float MIN_MOUSE_SENSITIVITY = 0.1f; //!< マウス感度倍率の下限です。
    static constexpr float MAX_MOUSE_SENSITIVITY = 3.0f; //!< マウス感度倍率の上限です。

    float m_masterVolume = 0.8f; //!< 全体音量のスライダー値(0～1)です。
    float m_effectsVolume = 1.0f; //!< ゲーム内効果音のスライダー値(0～1)です。
    float m_interfaceVolume = 0.7f; //!< メニュー操作音のスライダー値(0～1)です。
    float m_mouseSensitivity = 1.0f; //!< 視点操作の感度倍率です。
    ClientKeys m_bindings; //!< プレイヤーの操作ごとのキー配置です。
    // 保存が必要な変更があるかを調べます。
    bool operator==(const ClientOptions&) const = default;
};

/**
 * @brief 個人設定を有効範囲へ丸めます。
 * @param[in] _options 丸める前の設定です。
 * @return 音量を0～1、感度を上下限の範囲へ丸めた設定です。非有限値は既定値へ戻します。
 */
ClientOptions ClampClientOptions(const ClientOptions& _options);
