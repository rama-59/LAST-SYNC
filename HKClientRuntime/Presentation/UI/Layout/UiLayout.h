#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "HKClientRuntime/Presentation/UI/Hud/HudState.h"

/** @brief UIデータで使用する2次元値です。 */
struct UiVector2
{
    float m_x = 0.0f;
    float m_y = 0.0f;
    bool operator==(const UiVector2& _other) const = default;
};

/** @brief UIデータで使用するRGBA値です。 */
struct UiVector4
{
    float m_x = 1.0f;
    float m_y = 1.0f;
    float m_z = 1.0f;
    float m_w = 1.0f;
    bool operator==(const UiVector4& _other) const = default;
};

/** @brief UI要素の描画種別です。 */
enum class UI_ELEMENT_TYPE
{
    SPRITE,
    PANEL,
    TEXT,
    BAR,
};
/** @brief 画面上の基準位置です。 */
enum class UI_ANCHOR
{
    TOP_LEFT,
    TOP_CENTER,
    TOP_RIGHT,
    MIDDLE_LEFT,
    CENTER,
    MIDDLE_RIGHT,
    BOTTOM_LEFT,
    BOTTOM_CENTER,
    BOTTOM_RIGHT,
};
/** @brief HUD値との結び付け種別です。 */
enum class UI_BINDING
{
    NONE,
    HP_FRACTION,
    HP_NUMBER,
    AMMO_NUMBER,
    RELOAD_FRACTION,
    MATCH_CLOCK,
    CENTER_STATUS_TEXT,
    MATCH_RESULT_TEXT,
    CROSSHAIR,
    SCOREBOARD_ANCHOR,
    HIT_MARKER,
    DAMAGE_DIRECTION,
    KILL_FEED,
    VIEWPORT_BACKGROUND,
};
/** @brief 参照解像度から実画面への拡縮方式です。 */
enum class UI_SCALE_MODE
{
    FIT_WIDTH,
    FIT_HEIGHT,
    STRETCH,
    PIXEL_PERFECT,
};
/** @brief テキストの水平揃えです。 */
enum class UI_TEXT_ALIGN
{
    LEFT,
    CENTER,
    RIGHT,
};
/** @brief Barの伸長方向です。 */
enum class UI_BAR_DIRECTION
{
    LEFT_TO_RIGHT,
    RIGHT_TO_LEFT,
    BOTTOM_TO_TOP,
    TOP_TO_BOTTOM,
};

/**
 * @brief 1つのUI要素を保存するデータです。
 */
struct UiElement
{
    std::string m_name;
    UI_ELEMENT_TYPE m_type = UI_ELEMENT_TYPE::PANEL;
    UI_ANCHOR m_anchor = UI_ANCHOR::TOP_LEFT;
    UiVector2 m_pivot{};
    UiVector2 m_offset{};
    UiVector2 m_size{};
    float m_scale = 1.0f;
    float m_rotationDegrees = 0.0f;
    UI_BINDING m_binding = UI_BINDING::NONE;
    UiVector4 m_tint{};
    float m_opacity = 1.0f;
    std::uint32_t m_visibleStateMask = 0;

    std::string m_texturePath;
    UiVector2 m_uvMin{};
    UiVector2 m_uvMax{ 1.0f, 1.0f };
    UiVector4 m_nineSlice{};

    float m_rounding = 0.0f;
    float m_borderThickness = 0.0f;

    std::string m_text;
    float m_fontScale = 1.0f;
    UI_TEXT_ALIGN m_textAlign = UI_TEXT_ALIGN::LEFT;

    UI_BAR_DIRECTION m_barDirection = UI_BAR_DIRECTION::LEFT_TO_RIGHT;
    UiVector4 m_backgroundColor{ 0.0f, 0.0f, 0.0f, 0.5f };
    bool operator==(const UiElement& _other) const = default;
};

/**
 * @brief 1画面分のUIレイアウトです。
 */
struct UiLayout
{
    std::string m_name = "Hud";
    UiVector2 m_referenceResolution{ 1920.0f, 1080.0f };
    UI_SCALE_MODE m_scaleMode = UI_SCALE_MODE::FIT_HEIGHT;
    std::vector<UiElement> m_elements;
    // 保存時の全項目と比較し、Undoで元に戻した場合も未保存かどうかを正しく判定します。
    bool operator==(const UiLayout& _other) const = default;
};

const char* ToString(UI_ELEMENT_TYPE _value);
const char* ToString(UI_ANCHOR _value);
const char* ToString(UI_BINDING _value);
const char* ToString(UI_SCALE_MODE _value);
const char* ToString(UI_TEXT_ALIGN _value);
const char* ToString(UI_BAR_DIRECTION _value);
bool TryParseUiElementType(const std::string& _text, UI_ELEMENT_TYPE& _value);
bool TryParseUiAnchor(const std::string& _text, UI_ANCHOR& _value);
bool TryParseUiBinding(const std::string& _text, UI_BINDING& _value);
bool TryParseUiScaleMode(const std::string& _text, UI_SCALE_MODE& _value);
bool TryParseUiTextAlign(const std::string& _text, UI_TEXT_ALIGN& _value);
bool TryParseUiBarDirection(const std::string& _text, UI_BAR_DIRECTION& _value);
std::string FormatHudStateMask(std::uint32_t _mask);
bool TryParseHudStateMask(const std::string& _text, std::uint32_t& _mask);
bool IsHudStateVisible(std::uint32_t _mask, HUD_STATE _state);
const UiElement* FindUiElement(const UiLayout& _layout, const std::string& _name);

