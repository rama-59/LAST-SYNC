#include "UiLayoutSerializer.h"

#include "08-Platform/DataPathResolver.h"
#include "10-Resource/JsonStoreSupport.h"
#include "HKClientRuntime/Presentation/UI/Layout/UiLayout.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace
{
    constexpr std::uint32_t UI_VERSION = 1;

    /** @brief 0から1の有限値か確認します。 */
    bool IsUnit(float _value) { return std::isfinite(_value) && _value >= 0.0f && _value <= 1.0f; }

    /** @brief UI要素の共通値が利用可能か確認します。 */
    bool IsValidElement(const UiElement& _element)
    {
        return !_element.m_name.empty()
            && _element.m_size.m_x >= 0.0f && _element.m_size.m_y >= 0.0f
            && _element.m_scale > 0.0f && std::isfinite(_element.m_rotationDegrees)
            && IsUnit(_element.m_pivot.m_x) && IsUnit(_element.m_pivot.m_y)
            && IsUnit(_element.m_tint.m_x) && IsUnit(_element.m_tint.m_y) && IsUnit(_element.m_tint.m_z) && IsUnit(_element.m_tint.m_w)
            && IsUnit(_element.m_opacity);
    }

    /** @brief 種別固有フィールドを入力ストリームから読み込みます。 */
    bool ReadSpecific(std::istream& _input, UiElement& _element)
    {
        std::string enumText;
        switch (_element.m_type)
        {
        case UI_ELEMENT_TYPE::SPRITE:
            _input >> std::quoted(_element.m_texturePath)
                >> _element.m_uvMin.m_x >> _element.m_uvMin.m_y >> _element.m_uvMax.m_x >> _element.m_uvMax.m_y
                >> _element.m_nineSlice.m_x >> _element.m_nineSlice.m_y >> _element.m_nineSlice.m_z >> _element.m_nineSlice.m_w;
            break;
        case UI_ELEMENT_TYPE::PANEL:
            _input >> _element.m_rounding >> _element.m_borderThickness;
            break;
        case UI_ELEMENT_TYPE::TEXT:
            _input >> std::quoted(_element.m_text) >> _element.m_fontScale >> enumText;
            if (!TryParseUiTextAlign(enumText, _element.m_textAlign))
            {
                return false;
            }
            break;
        case UI_ELEMENT_TYPE::BAR:
            _input >> enumText >> _element.m_backgroundColor.m_x >> _element.m_backgroundColor.m_y
                >> _element.m_backgroundColor.m_z >> _element.m_backgroundColor.m_w;
            if (!TryParseUiBarDirection(enumText, _element.m_barDirection))
            {
                return false;
            }
            break;
        }
        return static_cast<bool>(_input);
    }

    /** @brief 種別固有フィールドを出力ストリームへ保存します。 */
    void WriteSpecific(std::ostream& _output, const UiElement& _element)
    {
        switch (_element.m_type)
        {
        case UI_ELEMENT_TYPE::SPRITE:
            _output << std::quoted(_element.m_texturePath) << ' '
                << _element.m_uvMin.m_x << ' ' << _element.m_uvMin.m_y << ' ' << _element.m_uvMax.m_x << ' ' << _element.m_uvMax.m_y << ' '
                << _element.m_nineSlice.m_x << ' ' << _element.m_nineSlice.m_y << ' ' << _element.m_nineSlice.m_z << ' ' << _element.m_nineSlice.m_w;
            break;
        case UI_ELEMENT_TYPE::PANEL:
            _output << _element.m_rounding << ' ' << _element.m_borderThickness;
            break;
        case UI_ELEMENT_TYPE::TEXT:
            _output << std::quoted(_element.m_text) << ' ' << _element.m_fontScale << ' ' << ToString(_element.m_textAlign);
            break;
        case UI_ELEMENT_TYPE::BAR:
            _output << ToString(_element.m_barDirection) << ' '
                << _element.m_backgroundColor.m_x << ' ' << _element.m_backgroundColor.m_y << ' '
                << _element.m_backgroundColor.m_z << ' ' << _element.m_backgroundColor.m_w;
            break;
        }
    }
}

/** @brief UIレイアウト全体の保存値を検証します。 */
bool UiLayoutSerializer::IsValid(const UiLayout& _layout)
{
    if (_layout.m_name.empty() || _layout.m_referenceResolution.m_x <= 0.0f || _layout.m_referenceResolution.m_y <= 0.0f)
    {
        return false;
    }
    std::unordered_set<std::string> names;
    for (const UiElement& element : _layout.m_elements)
    {
        // 名前で要素を検索するため、同じ名前を持つ要素は受け付けません。
        if (!IsValidElement(element))
        {
            return false;
        }
        if (!names.insert(element.m_name).second)
        {
            return false;
        }
    }
    return true;
}

/** @brief HKUIファイルを読み込みます。 */
bool UiLayoutSerializer::Load(const std::string& _filePath, UiLayout& _layout)
{
    std::ifstream input(DataPathResolver::Resolve(_filePath));
    if (!input)
    {
        return false;
    }
    std::string signature;
    std::uint32_t version = 0;
    input >> signature >> version;
    if (signature != "HKUI" || version != UI_VERSION)
    {
        return false;
    }

    UiLayout restored;
    std::string token;
    std::string scaleModeText;
    input >> token >> std::quoted(restored.m_name);
    if (!input || token != "layout_name")
    {
        return false;
    }
    input >> token >> restored.m_referenceResolution.m_x >> restored.m_referenceResolution.m_y;
    if (!input || token != "reference")
    {
        return false;
    }
    input >> token >> scaleModeText;
    if (!input || token != "scale_mode")
    {
        return false;
    }
    if (!TryParseUiScaleMode(scaleModeText, restored.m_scaleMode))
    {
        return false;
    }

    while (input >> token)
    {
        if (token != "element")
        {
            return false;
        }
        UiElement element;
        std::string typeText, anchorText, bindingText, statesText;
        input >> std::quoted(element.m_name) >> typeText >> anchorText
            >> element.m_pivot.m_x >> element.m_pivot.m_y >> element.m_offset.m_x >> element.m_offset.m_y
            >> element.m_size.m_x >> element.m_size.m_y >> element.m_scale >> element.m_rotationDegrees >> bindingText
            >> element.m_tint.m_x >> element.m_tint.m_y >> element.m_tint.m_z >> element.m_tint.m_w >> element.m_opacity >> std::quoted(statesText);
        if (!input)
        {
            return false;
        }
        if (!TryParseUiElementType(typeText, element.m_type))
        {
            return false;
        }
        if (!TryParseUiAnchor(anchorText, element.m_anchor))
        {
            return false;
        }
        if (!TryParseUiBinding(bindingText, element.m_binding))
        {
            return false;
        }
        if (!TryParseHudStateMask(statesText, element.m_visibleStateMask))
        {
            return false;
        }
        if (!ReadSpecific(input, element))
        {
            return false;
        }
        restored.m_elements.push_back(std::move(element));
    }
    if (!IsValid(restored))
    {
        return false;
    }
    // 全要素を検証してから置き換え、読み込み失敗時に編集中のレイアウトを守ります。
    _layout = std::move(restored);
    return true;
}

/** @brief UIレイアウトをHKUIファイルへ保存します。 */
bool UiLayoutSerializer::Save(const std::string& _filePath, const UiLayout& _layout)
{
    if (!IsValid(_layout))
    {
        return false;
    }
    // 書き込み途中の失敗で元のレイアウトを失わないよう、完成した内容を一度に置き換えます。
    std::ostringstream output;
    output << "HKUI " << UI_VERSION << '\n';
    output << "layout_name " << std::quoted(_layout.m_name) << '\n';
    output << "reference " << _layout.m_referenceResolution.m_x << ' ' << _layout.m_referenceResolution.m_y << '\n';
    output << "scale_mode " << ToString(_layout.m_scaleMode) << '\n';
    output << std::setprecision(9);
    for (const UiElement& element : _layout.m_elements)
    {
        output << "element " << std::quoted(element.m_name) << ' ' << ToString(element.m_type) << ' ' << ToString(element.m_anchor) << ' '
            << element.m_pivot.m_x << ' ' << element.m_pivot.m_y << ' ' << element.m_offset.m_x << ' ' << element.m_offset.m_y << ' '
            << element.m_size.m_x << ' ' << element.m_size.m_y << ' ' << element.m_scale << ' ' << element.m_rotationDegrees << ' '
            << ToString(element.m_binding) << ' ' << element.m_tint.m_x << ' ' << element.m_tint.m_y << ' '
            << element.m_tint.m_z << ' ' << element.m_tint.m_w << ' ' << element.m_opacity << ' '
            << std::quoted(FormatHudStateMask(element.m_visibleStateMask)) << ' ';
        WriteSpecific(output, element);
        output << '\n';
    }
    if (!output.good())
    {
        return false;
    }
    return JsonStoreSupport::WriteAtomically(DataPathResolver::Resolve(_filePath), output.str());
}

