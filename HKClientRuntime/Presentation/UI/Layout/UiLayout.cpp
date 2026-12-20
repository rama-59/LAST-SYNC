#include "UiLayout.h"

#include <array>
#include <sstream>

namespace
{
    template <typename T, std::size_t Count>
    const char* FindEnumName(T _value, const std::array<std::pair<T, const char*>, Count>& _values)
    {
        for (const auto& entry : _values)
        {
            if (entry.first == _value)
            {
                return entry.second;
            }
        }
        return "Unknown";
    }

    template <typename T, std::size_t Count>
    bool ParseEnum(const std::string& _text, const std::array<std::pair<T, const char*>, Count>& _values, T& _value)
    {
        for (const auto& entry : _values)
        {
            if (_text == entry.second)
            {
                _value = entry.first;
                return true;
            }
        }
        return false;
    }

    constexpr std::array ELEMENT_TYPES{
        std::pair{ UI_ELEMENT_TYPE::SPRITE, "Sprite" }, std::pair{ UI_ELEMENT_TYPE::PANEL, "Panel" },
        std::pair{ UI_ELEMENT_TYPE::TEXT, "Text" }, std::pair{ UI_ELEMENT_TYPE::BAR, "Bar" } };
    constexpr std::array ANCHORS{
        std::pair{ UI_ANCHOR::TOP_LEFT, "TopLeft" }, std::pair{ UI_ANCHOR::TOP_CENTER, "TopCenter" },
        std::pair{ UI_ANCHOR::TOP_RIGHT, "TopRight" }, std::pair{ UI_ANCHOR::MIDDLE_LEFT, "MiddleLeft" },
        std::pair{ UI_ANCHOR::CENTER, "Center" }, std::pair{ UI_ANCHOR::MIDDLE_RIGHT, "MiddleRight" },
        std::pair{ UI_ANCHOR::BOTTOM_LEFT, "BottomLeft" }, std::pair{ UI_ANCHOR::BOTTOM_CENTER, "BottomCenter" },
        std::pair{ UI_ANCHOR::BOTTOM_RIGHT, "BottomRight" } };
    constexpr std::array BINDINGS{
        std::pair{ UI_BINDING::NONE, "None" }, std::pair{ UI_BINDING::HP_FRACTION, "HpFraction" },
        std::pair{ UI_BINDING::HP_NUMBER, "HpNumber" }, std::pair{ UI_BINDING::AMMO_NUMBER, "AmmoNumber" },
        std::pair{ UI_BINDING::RELOAD_FRACTION, "ReloadFraction" }, std::pair{ UI_BINDING::MATCH_CLOCK, "MatchClock" },
        std::pair{ UI_BINDING::CENTER_STATUS_TEXT, "CenterStatusText" }, std::pair{ UI_BINDING::MATCH_RESULT_TEXT, "MatchResultText" },
        std::pair{ UI_BINDING::CROSSHAIR, "Crosshair" }, std::pair{ UI_BINDING::SCOREBOARD_ANCHOR, "ScoreboardAnchor" },
        std::pair{ UI_BINDING::HIT_MARKER, "HitMarker" }, std::pair{ UI_BINDING::DAMAGE_DIRECTION, "DamageDirection" },
        std::pair{ UI_BINDING::KILL_FEED, "KillFeed" }, std::pair{ UI_BINDING::VIEWPORT_BACKGROUND, "ViewportBackground" } };
    constexpr std::array SCALE_MODES{
        std::pair{ UI_SCALE_MODE::FIT_WIDTH, "FitWidth" }, std::pair{ UI_SCALE_MODE::FIT_HEIGHT, "FitHeight" },
        std::pair{ UI_SCALE_MODE::STRETCH, "Stretch" }, std::pair{ UI_SCALE_MODE::PIXEL_PERFECT, "PixelPerfect" } };
    constexpr std::array TEXT_ALIGNS{
        std::pair{ UI_TEXT_ALIGN::LEFT, "Left" }, std::pair{ UI_TEXT_ALIGN::CENTER, "Center" }, std::pair{ UI_TEXT_ALIGN::RIGHT, "Right" } };
    constexpr std::array BAR_DIRECTIONS{
        std::pair{ UI_BAR_DIRECTION::LEFT_TO_RIGHT, "LR" }, std::pair{ UI_BAR_DIRECTION::RIGHT_TO_LEFT, "RL" },
        std::pair{ UI_BAR_DIRECTION::BOTTOM_TO_TOP, "BT" }, std::pair{ UI_BAR_DIRECTION::TOP_TO_BOTTOM, "TB" } };
    constexpr std::array HUD_STATES{
        std::pair{ HUD_STATE::DISCONNECTED, "Disconnected" }, std::pair{ HUD_STATE::CONNECTING, "Connecting" },
        std::pair{ HUD_STATE::WAITING_FOR_MATCH, "WaitingForMatch" }, std::pair{ HUD_STATE::ALIVE, "Alive" },
        std::pair{ HUD_STATE::DEAD, "Dead" }, std::pair{ HUD_STATE::MATCH_ENDED, "MatchEnded" },
        std::pair{ HUD_STATE::SPECTATING, "Spectating" } };
}

const char* ToString(UI_ELEMENT_TYPE _value) { return FindEnumName(_value, ELEMENT_TYPES); }
const char* ToString(UI_ANCHOR _value) { return FindEnumName(_value, ANCHORS); }
const char* ToString(UI_BINDING _value) { return FindEnumName(_value, BINDINGS); }
const char* ToString(UI_SCALE_MODE _value) { return FindEnumName(_value, SCALE_MODES); }
const char* ToString(UI_TEXT_ALIGN _value) { return FindEnumName(_value, TEXT_ALIGNS); }
const char* ToString(UI_BAR_DIRECTION _value) { return FindEnumName(_value, BAR_DIRECTIONS); }
bool TryParseUiElementType(const std::string& _text, UI_ELEMENT_TYPE& _value) { return ParseEnum(_text, ELEMENT_TYPES, _value); }
bool TryParseUiAnchor(const std::string& _text, UI_ANCHOR& _value) { return ParseEnum(_text, ANCHORS, _value); }
bool TryParseUiBinding(const std::string& _text, UI_BINDING& _value) { return ParseEnum(_text, BINDINGS, _value); }
bool TryParseUiScaleMode(const std::string& _text, UI_SCALE_MODE& _value) { return ParseEnum(_text, SCALE_MODES, _value); }
bool TryParseUiTextAlign(const std::string& _text, UI_TEXT_ALIGN& _value) { return ParseEnum(_text, TEXT_ALIGNS, _value); }
bool TryParseUiBarDirection(const std::string& _text, UI_BAR_DIRECTION& _value) { return ParseEnum(_text, BAR_DIRECTIONS, _value); }

/** @brief HUD状態集合を区切り文字列へ変換します。 */
std::string FormatHudStateMask(std::uint32_t _mask)
{
    std::string result;
    for (const auto& entry : HUD_STATES)
    {
        const auto bit = 1U << static_cast<std::uint32_t>(entry.first);
        if ((_mask & bit) == 0)
        {
            continue;
        }
        if (!result.empty())
        {
            result += '|';
        }
        result += entry.second;
    }
    return result;
}

/** @brief 区切り文字列からHUD状態集合を復元します。 */
bool TryParseHudStateMask(const std::string& _text, std::uint32_t& _mask)
{
    _mask = 0;
    if (_text.empty())
    {
        return true;
    }
    std::istringstream stream(_text);
    std::string token;
    while (std::getline(stream, token, '|'))
    {
        bool isFound = false;
        for (const auto& entry : HUD_STATES)
        {
            if (token != entry.second)
            {
                continue;
            }
            _mask |= 1U << static_cast<std::uint32_t>(entry.first);
            isFound = true;
            break;
        }
        if (!isFound)
        {
            return false;
        }
    }
    return true;
}

/** @brief 指定HUD状態で要素を表示するか確認します。 */
bool IsHudStateVisible(std::uint32_t _mask, HUD_STATE _state)
{
    return _mask == 0 || (_mask & (1U << static_cast<std::uint32_t>(_state))) != 0;
}

/** @brief 名前が一致するUI要素を検索します。 */
const UiElement* FindUiElement(const UiLayout& _layout, const std::string& _name)
{
    for (const UiElement& element : _layout.m_elements)
    {
        if (element.m_name == _name)
        {
            return &element;
        }
    }
    return nullptr;
}

