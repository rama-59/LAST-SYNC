#include "UiRenderer.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace
{
    /** @brief RGBAとOpacityをImGui色へ変換します。 */
    ImU32 MakeColor(const UiVector4& _color, float _opacity = 1.0f)
    {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(
            std::clamp(_color.m_x, 0.0f, 1.0f), std::clamp(_color.m_y, 0.0f, 1.0f),
            std::clamp(_color.m_z, 0.0f, 1.0f), std::clamp(_color.m_w * _opacity, 0.0f, 1.0f)));
    }

    /** @brief Bindingへ対応する表示文字列を取得します。 */
    const std::string& GetBoundText(const UiElement& _element, const UiDrawContext& _context)
    {
        switch (_element.m_binding)
        {
        case UI_BINDING::HP_NUMBER: return _context.m_hpText;
        case UI_BINDING::AMMO_NUMBER: return _context.m_ammoText;
        case UI_BINDING::MATCH_CLOCK: return _context.m_clockText;
        case UI_BINDING::CENTER_STATUS_TEXT: return _context.m_centerText;
        case UI_BINDING::MATCH_RESULT_TEXT: return _context.m_resultText;
        default: return _element.m_text;
        }
    }

    /** @brief Bindingへ対応する0から1のゲージ値を取得します。 */
    float GetBoundFraction(const UiElement& _element, const UiDrawContext& _context)
    {
        if (_element.m_binding == UI_BINDING::HP_FRACTION)
        {
            return std::clamp(_context.m_hpFraction, 0.0f, 1.0f);
        }
        if (_element.m_binding == UI_BINDING::RELOAD_FRACTION)
        {
            return std::clamp(_context.m_reloadFraction, 0.0f, 1.0f);
        }
        return 1.0f;
    }

}

/**
 * @brief UI要素が現在の描画コンテキストで表示対象か確認します。
 * @param[in] _element 判定するUI要素です。
 * @param[in] _context 現在のHUD描画値です。
 * @return 状態マスクとBinding固有条件を満たす場合はtrueを返します。
 */
bool IsUiElementVisible(const UiElement& _element, const UiDrawContext& _context)
{
    if (!IsHudStateVisible(_element.m_visibleStateMask, _context.m_currentState))
    {
        return false;
    }
    if (_context.m_isMenuOverlayVisible
        && (_element.m_binding == UI_BINDING::CROSSHAIR || _element.m_binding == UI_BINDING::CENTER_STATUS_TEXT
            || _element.m_binding == UI_BINDING::HIT_MARKER || _element.m_binding == UI_BINDING::DAMAGE_DIRECTION
            || _element.m_binding == UI_BINDING::SCOREBOARD_ANCHOR))
    {
        // メニュー操作中は照準や戦闘表示を隠し、メニューに重ならないようにします。
        return false;
    }
    if (_element.m_binding == UI_BINDING::RELOAD_FRACTION)
    {
        return _context.m_isReloadActive;
    }
    if (_element.m_binding == UI_BINDING::SCOREBOARD_ANCHOR)
    {
        return _context.m_isScoreboardVisible && !_context.m_usesModeScoreboard;
    }
    if (_element.m_binding == UI_BINDING::CENTER_STATUS_TEXT)
    {
        return !_context.m_centerText.empty();
    }
    if (_element.m_binding == UI_BINDING::MATCH_RESULT_TEXT)
    {
        return !_context.m_resultText.empty();
    }
    if (_element.m_binding == UI_BINDING::HIT_MARKER)
    {
        return _context.m_hitMarkerIntensity > 0.0f;
    }
    if (_element.m_binding == UI_BINDING::DAMAGE_DIRECTION)
    {
        return !_context.m_damageIndicators.empty();
    }
    if (_element.m_binding == UI_BINDING::KILL_FEED)
    {
        return !_context.m_killFeedLines.empty();
    }
    return true;
}

/** @brief 要素の現在画面上の矩形を解決します。 */
UiRect UiRenderer::ResolveElementRect(const UiLayout& _layout, const UiElement& _element, const UiDrawContext& _context)
{
    UiVector2 imageSize{};
    if (_element.m_type == UI_ELEMENT_TYPE::SPRITE)
    {
        imageSize = m_textureCache.GetImageSize(_element.m_texturePath);
    }
    UiRect rect = ResolveRect(_element, _layout.m_referenceResolution, _context.m_screenSize, imageSize, _layout.m_scaleMode);
    rect.m_min.x += _context.m_originOffset.x;
    const bool topAnchored = _element.m_anchor == UI_ANCHOR::TOP_CENTER || _element.m_anchor == UI_ANCHOR::TOP_RIGHT
        || _element.m_anchor == UI_ANCHOR::TOP_LEFT;
    const float originY = _context.m_originOffset.y + (topAnchored && _element.m_binding != UI_BINDING::VIEWPORT_BACKGROUND
        ? _context.m_topInset : 0.0f);
    rect.m_min.y += originY;
    rect.m_max.x += _context.m_originOffset.x;
    rect.m_max.y += originY;
    return rect;
}

/** @brief レイアウト内の汎用UI要素を配列順に描画します。 */
void UiRenderer::Draw(const UiLayout& _layout, const UiDrawContext& _context)
{
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport == nullptr)
    {
        return;
    }
    // 背景DrawListでは外部テクスチャの描画コマンドが欠落するため、透明な通常ウィンドウをHUDレイヤーにします。
    // HUDはデバッグUIより先に登録されるため、MAPより手前、エディタパネルより奥へ表示されます。
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->Size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    constexpr ImGuiWindowFlags HUD_FLAGS = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav
        | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##HKHudLayer", nullptr, HUD_FLAGS);
    if (ImDrawList* drawList = ImGui::GetWindowDrawList())
    {
        DrawToDrawList(_layout, _context, *drawList);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

/** @brief 指定ImGuiドローリストへUIを描画します。 */
void UiRenderer::DrawToDrawList(const UiLayout& _layout, const UiDrawContext& _context, ImDrawList& _drawList)
{
    m_textureCache.BeginFrame();
    for (const UiElement& element : _layout.m_elements)
    {
        if (!IsUiElementVisible(element, _context))
        {
            continue;
        }
        DrawElement(_layout, element, _context, _drawList);
    }
}

/** @brief 1要素を種別に応じて描画します。 */
void UiRenderer::DrawElement(const UiLayout& _layout, const UiElement& _element, const UiDrawContext& _context, ImDrawList& _drawList)
{
    const UiRect rect = ResolveElementRect(_layout, _element, _context);
    const UiVector2 layoutScale = ResolveUiScale(_layout.m_referenceResolution, _context.m_screenSize, _layout.m_scaleMode);
    const UiVector2 scale{ layoutScale.m_x * _element.m_scale, layoutScale.m_y * _element.m_scale };
    // 文字・9sliceの枠も矩形と同じ倍率にし、縮小時の被りを防ぎます。
    const float fontSize = ImGui::GetFontSize() * _element.m_fontScale * (std::min)(scale.m_x, scale.m_y);
    if (DrawFeedbackElement(_element, rect, _context, fontSize, _drawList))
    {
        return;
    }
    const ImU32 tint = MakeColor(_element.m_tint, _element.m_opacity);
    // Spriteは矩形・9slice・回転で同じ経路から画面へ配置できるよう、自己矩形ではクリップしません。
    // 描画先ビューポートのクリップはImGui側で維持されるため、画面外へは描画されません。
    const bool shouldClip = _element.m_type != UI_ELEMENT_TYPE::SPRITE;
    if (shouldClip)
    {
        _drawList.PushClipRect(rect.m_min, rect.m_max, true);
    }
    switch (_element.m_type)
    {
    case UI_ELEMENT_TYPE::SPRITE:
        DrawSprite(_element, rect, scale, tint, _drawList);
        break;
    case UI_ELEMENT_TYPE::PANEL:
        _drawList.AddRectFilled(rect.m_min, rect.m_max, tint, _element.m_rounding);
        if (_element.m_borderThickness > 0.0f)
        {
            _drawList.AddRect(rect.m_min, rect.m_max, IM_COL32(255, 255, 255, 190), _element.m_rounding, 0, _element.m_borderThickness);
        }
        break;
    case UI_ELEMENT_TYPE::TEXT:
    {
        const std::string& text = GetBoundText(_element, _context);
        const ImVec2 textSize = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str());
        float x = rect.m_min.x;
        if (_element.m_textAlign == UI_TEXT_ALIGN::CENTER)
        {
            x += ((rect.m_max.x - rect.m_min.x) - textSize.x) * 0.5f;
        }
        if (_element.m_textAlign == UI_TEXT_ALIGN::RIGHT)
        {
            x = rect.m_max.x - textSize.x;
        }
        _drawList.AddText(ImGui::GetFont(), fontSize, ImVec2(x, rect.m_min.y), tint, text.c_str());
        break;
    }
    case UI_ELEMENT_TYPE::BAR:
    {
        _drawList.AddRectFilled(rect.m_min, rect.m_max, MakeColor(_element.m_backgroundColor));
        const float value = GetBoundFraction(_element, _context);
        ImVec2 fillMin = rect.m_min;
        ImVec2 fillMax = rect.m_max;
        if (_element.m_barDirection == UI_BAR_DIRECTION::LEFT_TO_RIGHT)
        {
            fillMax.x = rect.m_min.x + (rect.m_max.x - rect.m_min.x) * value;
        }
        else if (_element.m_barDirection == UI_BAR_DIRECTION::RIGHT_TO_LEFT)
        {
            fillMin.x = rect.m_max.x - (rect.m_max.x - rect.m_min.x) * value;
        }
        else if (_element.m_barDirection == UI_BAR_DIRECTION::BOTTOM_TO_TOP)
        {
            fillMin.y = rect.m_max.y - (rect.m_max.y - rect.m_min.y) * value;
        }
        else
        {
            fillMax.y = rect.m_min.y + (rect.m_max.y - rect.m_min.y) * value;
        }
        _drawList.AddRectFilled(fillMin, fillMax, tint);
        break;
    }
    }
    if (shouldClip)
    {
        _drawList.PopClipRect();
    }
}

/** @brief Sprite要素を通常、回転、9sliceのいずれかで描画します。 */
void UiRenderer::DrawSprite(const UiElement& _element, const UiRect& _rect, UiVector2 _scale, ImU32 _color, ImDrawList& _drawList)
{
    const ImTextureRef texture = m_textureCache.GetOrLoad(_element.m_texturePath);
    if (texture.GetTexID() == ImTextureID_Invalid)
    {
        return;
    }
    const ImVec2 uvMin(_element.m_uvMin.m_x, _element.m_uvMin.m_y);
    const ImVec2 uvMax(_element.m_uvMax.m_x, _element.m_uvMax.m_y);
    const bool isNineSlice = _element.m_nineSlice.m_x > 0.0f || _element.m_nineSlice.m_y > 0.0f
        || _element.m_nineSlice.m_z > 0.0f || _element.m_nineSlice.m_w > 0.0f;
    if (isNineSlice && std::abs(_element.m_rotationDegrees) < 0.001f)
    {
        const UiVector2 imageSize = m_textureCache.GetImageSize(_element.m_texturePath);
        const float width = _rect.m_max.x - _rect.m_min.x;
        const float height = _rect.m_max.y - _rect.m_min.y;
        // 枠だけで矩形を超える場合は枠を縮めます。枠幅が0の軸では割り算をしません。
        float horizontalScale = _scale.m_x;
        if ((_element.m_nineSlice.m_x + _element.m_nineSlice.m_z) > 0.0f)
        {
            horizontalScale = (std::min)(_scale.m_x, width / (_element.m_nineSlice.m_x + _element.m_nineSlice.m_z));
        }
        float verticalScale = _scale.m_y;
        if ((_element.m_nineSlice.m_y + _element.m_nineSlice.m_w) > 0.0f)
        {
            verticalScale = (std::min)(_scale.m_y, height / (_element.m_nineSlice.m_y + _element.m_nineSlice.m_w));
        }
        const float xs[4] = { _rect.m_min.x, _rect.m_min.x + _element.m_nineSlice.m_x * horizontalScale,
            _rect.m_max.x - _element.m_nineSlice.m_z * horizontalScale, _rect.m_max.x };
        const float ys[4] = { _rect.m_min.y, _rect.m_min.y + _element.m_nineSlice.m_y * verticalScale,
            _rect.m_max.y - _element.m_nineSlice.m_w * verticalScale, _rect.m_max.y };
        const float uvWidth = uvMax.x - uvMin.x;
        const float uvHeight = uvMax.y - uvMin.y;
        const float us[4] = { uvMin.x, uvMin.x + uvWidth * _element.m_nineSlice.m_x / (std::max)(imageSize.m_x, 1.0f),
            uvMax.x - uvWidth * _element.m_nineSlice.m_z / (std::max)(imageSize.m_x, 1.0f), uvMax.x };
        const float vs[4] = { uvMin.y, uvMin.y + uvHeight * _element.m_nineSlice.m_y / (std::max)(imageSize.m_y, 1.0f),
            uvMax.y - uvHeight * _element.m_nineSlice.m_w / (std::max)(imageSize.m_y, 1.0f), uvMax.y };
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                const ImVec2 size(xs[column + 1] - xs[column], ys[row + 1] - ys[row]);
                if (size.x <= 0.0f || size.y <= 0.0f)
                {
                    continue;
                }
                _drawList.AddImage(texture, ImVec2(xs[column], ys[row]), ImVec2(xs[column + 1], ys[row + 1]),
                    ImVec2(us[column], vs[row]), ImVec2(us[column + 1], vs[row + 1]), _color);
            }
        }
        return;
    }
    if (std::abs(_element.m_rotationDegrees) < 0.001f)
    {
        _drawList.AddImage(texture, _rect.m_min, _rect.m_max, uvMin, uvMax, _color);
        return;
    }
    ImVec2 corners[4]{};
    GetRotatedRectCorners(_rect, _element.m_pivot, _element.m_rotationDegrees, corners);
    _drawList.AddImageQuad(texture, corners[0], corners[1], corners[2], corners[3],
        uvMin, ImVec2(uvMax.x, uvMin.y), uvMax, ImVec2(uvMin.x, uvMax.y), _color);
}

/** @brief 戦闘フィードバック要素を要素の矩形内へ図形で描画します。 */
bool UiRenderer::DrawFeedbackElement(const UiElement& _element, const UiRect& _rect, const UiDrawContext& _context, float _fontSize, ImDrawList& _drawList)
{
    const ImVec2 center((_rect.m_min.x + _rect.m_max.x) * 0.5f, (_rect.m_min.y + _rect.m_max.y) * 0.5f);
    const float halfExtent = (std::min)(_rect.m_max.x - _rect.m_min.x, _rect.m_max.y - _rect.m_min.y) * 0.5f;
    if (_element.m_binding == UI_BINDING::HIT_MARKER)
    {
        // 照準を隠さないよう中心を空けた斜め4本線で描き、撃破時は赤く大きくします。
        const float intensity = std::clamp(_context.m_hitMarkerIntensity, 0.0f, 1.0f);
        float sizeScale = 1.0f;
        float thicknessRatio = 0.12f;
        if (_context.m_isKillHitMarker)
        {
            sizeScale = 1.25f;
            thicknessRatio = 0.16f;
        }
        const float outer = halfExtent * sizeScale;
        const float inner = outer * 0.4f;
        const float thickness = (std::max)(2.0f, outer * thicknessRatio);
        const UiVector4 killColor{ 1.0f, 0.25f, 0.22f, _element.m_tint.m_w };
        ImU32 color;
        if (_context.m_isKillHitMarker)
        {
            color = MakeColor(killColor, _element.m_opacity * intensity);
        }
        else
        {
            color = MakeColor(_element.m_tint, _element.m_opacity * intensity);
        }
        const ImU32 shadow = IM_COL32(0, 0, 0, static_cast<int>(140.0f * intensity * _element.m_opacity));
        for (const float signX : { -1.0f, 1.0f })
        {
            for (const float signY : { -1.0f, 1.0f })
            {
                const ImVec2 from(center.x + signX * inner * 0.7071f, center.y + signY * inner * 0.7071f);
                const ImVec2 to(center.x + signX * outer * 0.7071f, center.y + signY * outer * 0.7071f);
                _drawList.AddLine(from, to, shadow, thickness + 2.0f);
                _drawList.AddLine(from, to, color, thickness);
            }
        }
        return true;
    }
    if (_element.m_binding == UI_BINDING::DAMAGE_DIRECTION)
    {
        // 画面角度0が上なので、ImGuiの角度(0が右・時計回り)へは-90度ずらします。
        constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
        constexpr float ARC_HALF_WIDTH_RADIANS = 0.38f;
        const float thickness = (std::max)(4.0f, halfExtent * 0.05f);
        for (const UiDamageIndicatorView& indicator : _context.m_damageIndicators)
        {
            const float alpha = std::clamp(indicator.m_alpha, 0.0f, 1.0f) * _element.m_opacity;
            const ImU32 color = MakeColor(_element.m_tint, alpha);
            const float angle = (indicator.m_angleDegrees - 90.0f) * DEGREES_TO_RADIANS;
            _drawList.PathArcTo(center, halfExtent, angle - ARC_HALF_WIDTH_RADIANS, angle + ARC_HALF_WIDTH_RADIANS, 24);
            _drawList.PathStroke(color, ImDrawFlags_None, thickness);
            const ImVec2 direction(std::cos(angle), std::sin(angle));
            const ImVec2 side(-direction.y, direction.x);
            const float tipRadius = halfExtent + thickness * 3.0f;
            const float baseRadius = halfExtent + thickness * 0.5f;
            const float baseHalf = thickness * 1.6f;
            _drawList.AddTriangleFilled(
                ImVec2(center.x + direction.x * tipRadius, center.y + direction.y * tipRadius),
                ImVec2(center.x + direction.x * baseRadius + side.x * baseHalf, center.y + direction.y * baseRadius + side.y * baseHalf),
                ImVec2(center.x + direction.x * baseRadius - side.x * baseHalf, center.y + direction.y * baseRadius - side.y * baseHalf),
                color);
        }
        return true;
    }
    if (_element.m_binding == UI_BINDING::KILL_FEED)
    {
        ImFont* font = ImGui::GetFont();
        const float rowHeight = _fontSize * 1.55f;
        const float padding = _fontSize * 0.45f;
        const float iconWidth = _fontSize * 1.4f;
        _drawList.PushClipRect(_rect.m_min, _rect.m_max, true);
        float y = _rect.m_min.y;
        for (const UiKillFeedLine& line : _context.m_killFeedLines)
        {
            if (y + rowHeight > _rect.m_max.y)
            {
                break;
            }
            const float alpha = std::clamp(line.m_alpha, 0.0f, 1.0f) * _element.m_opacity;
            const ImVec2 killerSize = font->CalcTextSizeA(_fontSize, FLT_MAX, 0.0f, line.m_killerText.c_str());
            const ImVec2 victimSize = font->CalcTextSizeA(_fontSize, FLT_MAX, 0.0f, line.m_victimText.c_str());
            float killerGap = 0.0f;
            if (!line.m_killerText.empty())
            {
                killerGap = padding;
            }
            const float rowWidth = padding * 2.0f + killerSize.x + killerGap + iconWidth + padding + victimSize.x;
            float x = _rect.m_max.x - rowWidth;
            if (_element.m_textAlign == UI_TEXT_ALIGN::LEFT)
            {
                x = _rect.m_min.x;
            }
            else if (_element.m_textAlign == UI_TEXT_ALIGN::CENTER)
            {
                x = _rect.m_min.x + ((_rect.m_max.x - _rect.m_min.x) - rowWidth) * 0.5f;
            }
            const bool isLocal = line.m_isLocalKiller || line.m_isLocalVictim;
            ImU32 backgroundColor;
            if (isLocal)
            {
                backgroundColor = IM_COL32(40, 60, 90, static_cast<int>(200 * alpha));
            }
            else
            {
                backgroundColor = IM_COL32(10, 12, 18, static_cast<int>(165 * alpha));
            }
            _drawList.AddRectFilled(ImVec2(x, y), ImVec2(x + rowWidth, y + rowHeight - 4.0f), backgroundColor, 4.0f);
            if (isLocal)
            {
                _drawList.AddRect(ImVec2(x, y), ImVec2(x + rowWidth, y + rowHeight - 4.0f), MakeColor(_element.m_tint, alpha * 0.8f), 4.0f, 0, 1.5f);
            }
            const float textY = y + (rowHeight - 4.0f - _fontSize) * 0.5f;
            float cursor = x + padding;
            const ImU32 localColor = IM_COL32(255, 214, 90, static_cast<int>(255 * alpha));
            const ImU32 enemyColor = MakeColor(_element.m_tint, alpha);
            if (!line.m_killerText.empty())
            {
                ImU32 killerColor = enemyColor;
                if (line.m_isLocalKiller)
                {
                    killerColor = localColor;
                }
                _drawList.AddText(font, _fontSize, ImVec2(cursor, textY), killerColor, line.m_killerText.c_str());
                cursor += killerSize.x + killerGap;
            }
            // 武器アイコンの代わりに照準記号を図形で描きます。
            const ImVec2 iconCenter(cursor + iconWidth * 0.5f, y + (rowHeight - 4.0f) * 0.5f);
            const float iconRadius = _fontSize * 0.36f;
            const ImU32 iconColor = IM_COL32(255, 90, 80, static_cast<int>(255 * alpha));
            _drawList.AddCircle(iconCenter, iconRadius, iconColor, 16, 1.8f);
            _drawList.AddLine(ImVec2(iconCenter.x - iconRadius * 1.5f, iconCenter.y), ImVec2(iconCenter.x + iconRadius * 1.5f, iconCenter.y), iconColor, 1.8f);
            _drawList.AddLine(ImVec2(iconCenter.x, iconCenter.y - iconRadius * 1.5f), ImVec2(iconCenter.x, iconCenter.y + iconRadius * 1.5f), iconColor, 1.8f);
            cursor += iconWidth + padding;
            ImU32 victimColor = enemyColor;
            if (line.m_isLocalVictim)
            {
                victimColor = localColor;
            }
            _drawList.AddText(font, _fontSize, ImVec2(cursor, textY), victimColor, line.m_victimText.c_str());
            y += rowHeight;
        }
        _drawList.PopClipRect();
        return true;
    }
    return false;
}

/** @brief 指定画像をキャッシュから外して再読み込み可能にします。 */
void UiRenderer::ReloadTexture(const std::string& _path) { m_textureCache.Reload(_path); }
/** @brief エディタのサムネイル表示用に画像を取得します。 */
ImTextureRef UiRenderer::GetTexturePreview(const std::string& _path) { return m_textureCache.GetOrLoad(_path); }
/** @brief 全画像リソースを解放します。 */
void UiRenderer::Clear() { m_textureCache.Clear(); }

