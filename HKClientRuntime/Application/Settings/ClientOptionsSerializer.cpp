#include "ClientOptionsSerializer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <Windows.h>

#include "08-Platform/DataPathResolver.h"

namespace
{
    constexpr std::uint32_t OPTIONS_VERSION = 1;
    constexpr char OPTIONS_SIGNATURE[] = "HKCLIENT_OPTIONS";

    // 非有限値を既定値へ戻してから範囲へ丸める関数
    float ClampOrDefault(float _value, float _fallback, float _minimum, float _maximum)
    {
        if (!std::isfinite(_value))
        {
            return _fallback;
        }
        return std::clamp(_value, _minimum, _maximum);
    }
}

const std::array<ClientKeys::Binding, ClientKeys::Count> ClientKeys::bindings{{
    {"forward", "前進", 'W'}, {"backward", "後退", 'S'}, {"left", "左移動", 'A'}, {"right", "右移動", 'D'},
    {"jump", "ジャンプ", VK_SPACE}, {"crouch", "しゃがみ", VK_CONTROL}, {"sprint", "ダッシュ", VK_SHIFT},
    {"fire", "射撃", VK_LBUTTON}, {"aim", "照準 / 旋回", VK_RBUTTON}, {"reload", "リロード", 'R'},
    {"scoreboard", "スコア", VK_TAB}, {"map", "マップ", 'M'},
    {"forward_alt", "前進（予備）", VK_UP}, {"backward_alt", "後退（予備）", VK_DOWN},
    {"left_alt", "左移動（予備）", VK_LEFT}, {"right_alt", "右移動（予備）", VK_RIGHT}
}};

// 保存値がない場合も、従来のキーボードとマウス操作を維持します。
ClientKeys::ClientKeys()
{
    for (int i = 0; i < Count; ++i) keys[i] = bindings[i].initial;
}

// 左右の修飾キーは入力層と同じ共通コードを使い、Escとデバッグ用F1～F3は割り当てません。
std::string ClientKeys::Label(int key)
{
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return std::string(1, static_cast<char>(key));
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) return "Num " + std::to_string(key - VK_NUMPAD0);
    if (key >= VK_F4 && key <= VK_F12) return "F" + std::to_string(key - VK_F1 + 1);
    switch (key)
    {
    case VK_LBUTTON: return "マウス左";
    case VK_RBUTTON: return "マウス右";
    case VK_MBUTTON: return "マウス中";
    case VK_XBUTTON1: return "マウス4";
    case VK_XBUTTON2: return "マウス5";
    case VK_SPACE: return "Space";
    case VK_SHIFT: return "Shift";
    case VK_CONTROL: return "Ctrl";
    case VK_MENU: return "Alt";
    case VK_TAB: return "Tab";
    case VK_RETURN: return "Enter";
    case VK_BACK: return "Backspace";
    case VK_UP: return "上";
    case VK_DOWN: return "下";
    case VK_LEFT: return "左";
    case VK_RIGHT: return "右";
    case VK_HOME: return "Home";
    case VK_END: return "End";
    case VK_PRIOR: return "Page Up";
    case VK_NEXT: return "Page Down";
    case VK_DELETE: return "Delete";
    case VK_INSERT: return "Insert";
    case VK_OEM_COMMA: return ",";
    case VK_OEM_PERIOD: return ".";
    case VK_OEM_MINUS: return "-";
    default: return {};
    }
}

// 交換後も全操作を使えるよう、同じキーを二つの操作に残しません。
bool ClientKeys::Assign(Action action, int key)
{
    if (static_cast<unsigned>(action) >= Count || Label(key).empty()) return false;
    const auto used = std::find(keys.begin(), keys.end(), key);
    if (used != keys.end()) *used = keys[action];
    keys[action] = key;
    return true;
}

// ファイルの未知のキーや重複が実際の入力へ渡らないようにします。
bool ClientKeys::IsValid() const
{
    std::array<bool, 256> seen{};
    for (int key : keys)
    {
        if (key < 0 || key >= static_cast<int>(seen.size()) || seen[key] || Label(key).empty()) return false;
        seen[key] = true;
    }
    return true;
}

// 各スライダーの値を丸め、キー配置だけが壊れている場合は配置だけを初期化します。
ClientOptions ClampClientOptions(const ClientOptions& _options)
{
    const ClientOptions defaults;
    ClientOptions clamped;
    clamped.m_masterVolume = ClampOrDefault(_options.m_masterVolume, defaults.m_masterVolume, 0.0f, 1.0f);
    clamped.m_effectsVolume = ClampOrDefault(_options.m_effectsVolume, defaults.m_effectsVolume, 0.0f, 1.0f);
    clamped.m_interfaceVolume = ClampOrDefault(_options.m_interfaceVolume, defaults.m_interfaceVolume, 0.0f, 1.0f);
    clamped.m_mouseSensitivity = ClampOrDefault(
        _options.m_mouseSensitivity,
        defaults.m_mouseSensitivity,
        ClientOptions::MIN_MOUSE_SENSITIVITY,
        ClientOptions::MAX_MOUSE_SENSITIVITY);
    if (_options.m_bindings.IsValid()) clamped.m_bindings = _options.m_bindings;
    return clamped;
}

// 旧版にないキー配置は初期値を使い、1行ごとに読み込みます。
bool ClientOptionsSerializer::Load(const std::string& _filePath, ClientOptions& _options)
{
    std::ifstream input(DataPathResolver::Resolve(_filePath));
    if (!input)
    {
        return false;
    }

    std::string signature;
    std::uint32_t version = 0;
    input >> signature >> version;
    if (signature != OPTIONS_SIGNATURE || version != OPTIONS_VERSION)
    {
        return false;
    }

    ClientOptions restored;
    std::string key;
    while (input >> key)
    {
        float* target = nullptr;
        if (key.starts_with("bind_"))
        {
            std::string line;
            std::getline(input, line);
            for (int i = 0; i < ClientKeys::Count; ++i)
            {
                if (key.compare(5, std::string::npos, ClientKeys::bindings[i].name) != 0) continue;
                std::istringstream value(line);
                int code = 0;
                if (value >> code) restored.m_bindings.keys[i] = code;
                break;
            }
            continue;
        }
        if (key == "master_volume")
        {
            target = &restored.m_masterVolume;
        }
        else if (key == "effects_volume")
        {
            target = &restored.m_effectsVolume;
        }
        else if (key == "interface_volume")
        {
            target = &restored.m_interfaceVolume;
        }
        else if (key == "mouse_sensitivity")
        {
            target = &restored.m_mouseSensitivity;
        }

        if (target == nullptr)
        {
            // 新しい版で増えたキーは読み飛ばし、古い実行ファイルでも起動できるようにします。
            input.ignore((std::numeric_limits<std::streamsize>::max)(), '\n');
            continue;
        }
        input >> *target;
        if (!input)
        {
            return false;
        }
    }

    _options = ClampClientOptions(restored);
    return true;
}

// 旧版も読み飛ばせる追加項目として、操作名と仮想キーを保存します。
bool ClientOptionsSerializer::Save(const std::string& _filePath, const ClientOptions& _options)
{
    const std::filesystem::path outputPath = DataPathResolver::Resolve(_filePath);
    if (outputPath.has_parent_path())
    {
        std::error_code errorCode;
        std::filesystem::create_directories(outputPath.parent_path(), errorCode);
        if (errorCode)
        {
            return false;
        }
    }

    std::ofstream output(outputPath, std::ios::trunc);
    if (!output)
    {
        return false;
    }

    const ClientOptions clamped = ClampClientOptions(_options);
    output << OPTIONS_SIGNATURE << ' ' << OPTIONS_VERSION << '\n'
        << "master_volume " << clamped.m_masterVolume << '\n'
        << "effects_volume " << clamped.m_effectsVolume << '\n'
        << "interface_volume " << clamped.m_interfaceVolume << '\n'
        << "mouse_sensitivity " << clamped.m_mouseSensitivity << '\n';
    for (int i = 0; i < ClientKeys::Count; ++i)
    {
        output << "bind_" << ClientKeys::bindings[i].name << ' ' << clamped.m_bindings.keys[i] << '\n';
    }
    return output.good();
}
