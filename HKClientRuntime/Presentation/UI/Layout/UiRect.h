#pragma once

#include "HKClientRuntime/Presentation/UI/Layout/UiLayout.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

/** @brief 0,0原点で解決済みのUI矩形です。 */
struct UiRect
{
    ImVec2 m_min{};
    ImVec2 m_max{};
};

UiRect ResolveRect(const UiElement& _element, UiVector2 _referenceResolution, ImVec2 _screenSize, UiVector2 _imageSize = {});
UiRect ResolveRect(const UiElement& _element, UiVector2 _referenceResolution, ImVec2 _screenSize, UiVector2 _imageSize, UI_SCALE_MODE _scaleMode);
/**
 * @brief UI矩形の四隅をPivot周りの回転後座標へ変換します。
 * @param[in] _rect 回転前のUI矩形です。
 * @param[in] _pivot 矩形内で0から1のPivot座標です。
 * @param[in] _rotationDegrees 時計回りを正とする回転角度です。
 * @param[out] _outCorners TL、TR、BR、BL順の回転後座標です。nullptrなら何もしません。
 */
void GetRotatedRectCorners(const UiRect& _rect, UiVector2 _pivot, float _rotationDegrees, ImVec2 _outCorners[4]);
/** @brief 参照解像度から画面へ適用するXY倍率を取得します。 */
UiVector2 ResolveUiScale(UiVector2 _referenceResolution, ImVec2 _screenSize, UI_SCALE_MODE _scaleMode);
/** @brief スクリーン差分を回転要素のローカルOffset差分へ逆変換します。 */
UiVector2 ScreenDeltaToOffsetDelta(const UiElement& _element, ImVec2 _screenDelta, UiVector2 _referenceResolution, ImVec2 _screenSize, UI_SCALE_MODE _scaleMode);

