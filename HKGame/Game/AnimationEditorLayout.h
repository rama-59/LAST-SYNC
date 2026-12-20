#pragma once

#include <algorithm>
#include <cmath>

/** @brief アニメーションエディター固定レイアウトの矩形です。 */
struct AnimationEditorPanelRect
{
    float m_x = 0.0f;
    float m_y = 0.0f;
    float m_width = 0.0f;
    float m_height = 0.0f;

    /**
     * @brief 指定した座標が矩形内にあるか判定します。
     * @param[in] _x 判定対象のX座標です。
     * @param[in] _y 判定対象のY座標です。
     * @return 座標が矩形内の場合はtrueです。
     */
    bool Contains(float _x, float _y) const
    {
        return _x >= m_x && _x < m_x + m_width && _y >= m_y && _y < m_y + m_height;
    }
};

/** @brief 固定レイアウト計算に使用する作業領域とUI寸法です。 */
struct AnimationEditorLayoutInput
{
    float m_workX = 0.0f;
    float m_workY = 0.0f;
    float m_workWidth = 0.0f;
    float m_workHeight = 0.0f;
    float m_menuBottom = 0.0f;
    float m_uiScale = 1.0f;
    float m_minimumPanelWidth = 0.0f;
    float m_minimumPanelHeight = 0.0f;
};

/** @brief アニメーションエディターの固定パネルと3D操作領域です。 */
struct AnimationEditorFixedLayout
{
    AnimationEditorPanelRect m_rightPanel{};
    AnimationEditorPanelRect m_animationListPanel{};
    AnimationEditorPanelRect m_previewArea{};
    bool m_isValid = false;
};

/**
 * @brief 作業領域からアニメーションエディターの固定パネル矩形を計算します。
 * @param[in] _input 作業領域、メニューバー下端、UI倍率、最小パネル寸法です。
 * @return 2枚のパネルと3D操作領域が収まる場合は有効な固定レイアウトです。
 */
inline AnimationEditorFixedLayout ComputeAnimationEditorFixedLayout(
    const AnimationEditorLayoutInput& _input)
{
    AnimationEditorFixedLayout layout{};
    if (!(std::isfinite)(_input.m_workX) || !(std::isfinite)(_input.m_workY)
        || !(std::isfinite)(_input.m_workWidth) || !(std::isfinite)(_input.m_workHeight)
        || _input.m_workWidth <= 0.0f || _input.m_workHeight <= 0.0f)
    {
        return layout;
    }

    // 不正な倍率でパネルの寸法を計算しないよう、等倍へ戻します。
    float uiScale = 1.0f;
    if ((std::isfinite)(_input.m_uiScale) && _input.m_uiScale > 0.0f)
    {
        uiScale = _input.m_uiScale;
    }
    const float minimumWidth = (std::max)(0.0f, _input.m_minimumPanelWidth);
    const float minimumHeight = (std::max)(0.0f, _input.m_minimumPanelHeight);
    const float workBottom = _input.m_workY + _input.m_workHeight;
    if (!(std::isfinite)(workBottom))
    {
        return layout;
    }
    float workTop = _input.m_workY;
    if ((std::isfinite)(_input.m_menuBottom) && _input.m_menuBottom > workTop)
    {
        if (_input.m_menuBottom >= workBottom)
        {
            // メニューだけで作業領域を使い切る場合は、編集パネルを配置できません。
            return layout;
        }
        workTop = _input.m_menuBottom;
    }
    const float workHeight = workBottom - workTop;
    if (!(std::isfinite)(workHeight) || workHeight <= 0.0f)
    {
        return layout;
    }

    const float gap = (std::min)(6.0f * uiScale,
        0.02f * (std::min)(_input.m_workWidth, workHeight));
    const float preferredRightWidth = (std::max)(0.30f * _input.m_workWidth, 420.0f * uiScale);
    const float limitedRightWidth = (std::min)(preferredRightWidth, 640.0f * uiScale);
    const float rightWidth = (std::min)(limitedRightWidth, 0.45f * _input.m_workWidth);
    const float preferredListHeight = (std::max)(0.30f * workHeight, 240.0f * uiScale);
    const float limitedListHeight = (std::min)(preferredListHeight, 360.0f * uiScale);
    const float listHeight = (std::min)(limitedListHeight, 0.45f * workHeight);
    const float previewWidth = _input.m_workWidth - rightWidth - gap;
    const float previewHeight = workHeight - listHeight - gap;
    const float roundedMinimumWidth = std::ceil(minimumWidth);
    const float roundedMinimumHeight = std::ceil(minimumHeight);
    if (!(std::isfinite)(gap) || !(std::isfinite)(rightWidth) || !(std::isfinite)(listHeight)
        || std::floor(previewWidth) < roundedMinimumWidth
        || std::floor(previewHeight) < roundedMinimumHeight
        || std::floor(rightWidth) < roundedMinimumWidth
        || std::floor(listHeight) < roundedMinimumHeight)
    {
        // 非有限値や最小寸法を満たさない領域があれば、配置全体を無効にします。
        return layout;
    }

    layout.m_rightPanel = { _input.m_workX + previewWidth + gap, workTop, rightWidth, workHeight };
    layout.m_animationListPanel = { _input.m_workX, workTop + previewHeight + gap, previewWidth, listHeight };
    layout.m_previewArea = { _input.m_workX, workTop, previewWidth, previewHeight };
    if (!(std::isfinite)(layout.m_rightPanel.m_x) || !(std::isfinite)(layout.m_rightPanel.m_y)
        || !(std::isfinite)(layout.m_animationListPanel.m_y)
        || !(std::isfinite)(layout.m_previewArea.m_width) || !(std::isfinite)(layout.m_previewArea.m_height))
    {
        return AnimationEditorFixedLayout{};
    }
    layout.m_isValid = true;
    return layout;
}
