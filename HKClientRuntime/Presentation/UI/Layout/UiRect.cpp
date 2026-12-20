#include "UiRect.h"

#include <algorithm>
#include <cmath>

namespace
{
    /** @brief enumのAnchorを正規化座標へ変換します。 */
    UiVector2 GetAnchorPoint(UI_ANCHOR _anchor)
    {
        switch (_anchor)
        {
        case UI_ANCHOR::TOP_LEFT: return { 0.0f, 0.0f };
        case UI_ANCHOR::TOP_CENTER: return { 0.5f, 0.0f };
        case UI_ANCHOR::TOP_RIGHT: return { 1.0f, 0.0f };
        case UI_ANCHOR::MIDDLE_LEFT: return { 0.0f, 0.5f };
        case UI_ANCHOR::CENTER: return { 0.5f, 0.5f };
        case UI_ANCHOR::MIDDLE_RIGHT: return { 1.0f, 0.5f };
        case UI_ANCHOR::BOTTOM_LEFT: return { 0.0f, 1.0f };
        case UI_ANCHOR::BOTTOM_CENTER: return { 0.5f, 1.0f };
        case UI_ANCHOR::BOTTOM_RIGHT: return { 1.0f, 1.0f };
        default: return {};
        }
    }
}

/** @brief FitHeightでUI矩形を解決します。 */
UiRect ResolveRect(const UiElement& _element, UiVector2 _referenceResolution, ImVec2 _screenSize, UiVector2 _imageSize)
{
    return ResolveRect(_element, _referenceResolution, _screenSize, _imageSize, UI_SCALE_MODE::FIT_HEIGHT);
}

/** @brief 指定スケールモードでUI矩形を解決します。 */
UiRect ResolveRect(const UiElement& _element, UiVector2 _referenceResolution, ImVec2 _screenSize, UiVector2 _imageSize, UI_SCALE_MODE _scaleMode)
{
    const UiVector2 resolvedScale = ResolveUiScale(_referenceResolution, _screenSize,
        _element.m_binding == UI_BINDING::VIEWPORT_BACKGROUND ? UI_SCALE_MODE::STRETCH : _scaleMode);
    float scaleX = resolvedScale.m_x;
    float scaleY = resolvedScale.m_y;
    scaleX *= _element.m_scale;
    scaleY *= _element.m_scale;
    const UiVector2 anchor = GetAnchorPoint(_element.m_anchor);
    // 正のサイズ指定がない軸だけ、画像本来の大きさを使います。
    float baseWidth = _imageSize.m_x;
    if (_element.m_size.m_x > 0.0f)
    {
        baseWidth = _element.m_size.m_x;
    }
    float baseHeight = _imageSize.m_y;
    if (_element.m_size.m_y > 0.0f)
    {
        baseHeight = _element.m_size.m_y;
    }
    const ImVec2 resolvedSize(baseWidth * scaleX, baseHeight * scaleY);
    const ImVec2 anchorPosition(_screenSize.x * anchor.m_x, _screenSize.y * anchor.m_y);
    const ImVec2 minimum(
        anchorPosition.x + _element.m_offset.m_x * scaleX - resolvedSize.x * _element.m_pivot.m_x,
        anchorPosition.y + _element.m_offset.m_y * scaleY - resolvedSize.y * _element.m_pivot.m_y);
    return { minimum, ImVec2(minimum.x + resolvedSize.x, minimum.y + resolvedSize.y) };
}

/**
 * @brief UI矩形の四隅をPivot周りの回転後座標へ変換します。
 * @param[in] _rect 回転前のUI矩形です。
 * @param[in] _pivot 矩形内で0から1のPivot座標です。
 * @param[in] _rotationDegrees 時計回りを正とする回転角度です。
 * @param[out] _outCorners TL、TR、BR、BL順の回転後座標です。nullptrなら何もしません。
 */
void GetRotatedRectCorners(const UiRect& _rect, UiVector2 _pivot, float _rotationDegrees, ImVec2 _outCorners[4])
{
    if (_outCorners == nullptr)
    {
        return;
    }

    _outCorners[0] = _rect.m_min;
    _outCorners[1] = ImVec2(_rect.m_max.x, _rect.m_min.y);
    _outCorners[2] = _rect.m_max;
    _outCorners[3] = ImVec2(_rect.m_min.x, _rect.m_max.y);
    const ImVec2 pivotPosition(
        _rect.m_min.x + (_rect.m_max.x - _rect.m_min.x) * _pivot.m_x,
        _rect.m_min.y + (_rect.m_max.y - _rect.m_min.y) * _pivot.m_y);
    const float radians = _rotationDegrees * 3.14159265358979323846f / 180.0f;
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    for (int index = 0; index < 4; ++index)
    {
        ImVec2& corner = _outCorners[index];
        const float x = corner.x - pivotPosition.x;
        const float y = corner.y - pivotPosition.y;
        corner = ImVec2(pivotPosition.x + x * cosine - y * sine, pivotPosition.y + x * sine + y * cosine);
    }
}

/** @brief 参照解像度から画面へ適用するXY倍率を取得します。 */
UiVector2 ResolveUiScale(UiVector2 _referenceResolution, ImVec2 _screenSize, UI_SCALE_MODE _scaleMode)
{
    const float widthRatio = _screenSize.x / (std::max)(_referenceResolution.m_x, 1.0f);
    const float heightRatio = _screenSize.y / (std::max)(_referenceResolution.m_y, 1.0f);
    switch (_scaleMode)
    {
    case UI_SCALE_MODE::FIT_WIDTH: return { widthRatio, widthRatio };
    case UI_SCALE_MODE::FIT_HEIGHT: return { heightRatio, heightRatio };
    case UI_SCALE_MODE::STRETCH: return { widthRatio, heightRatio };
    case UI_SCALE_MODE::PIXEL_PERFECT: return { 1.0f, 1.0f };
    default: return { 1.0f, 1.0f };
    }
}

/** @brief スクリーン差分を回転要素のローカルOffset差分へ逆変換します。 */
UiVector2 ScreenDeltaToOffsetDelta(const UiElement& _element, ImVec2 _screenDelta, UiVector2 _referenceResolution, ImVec2 _screenSize, UI_SCALE_MODE _scaleMode)
{
    const float radians = -_element.m_rotationDegrees * 3.14159265358979323846f / 180.0f;
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    const float localX = _screenDelta.x * cosine - _screenDelta.y * sine;
    const float localY = _screenDelta.x * sine + _screenDelta.y * cosine;
    const UiVector2 scale = ResolveUiScale(_referenceResolution, _screenSize,
        _element.m_binding == UI_BINDING::VIEWPORT_BACKGROUND ? UI_SCALE_MODE::STRETCH : _scaleMode);
    return { localX / ((std::max)(scale.m_x * _element.m_scale, 0.0001f)), localY / ((std::max)(scale.m_y * _element.m_scale, 0.0001f)) };
}

