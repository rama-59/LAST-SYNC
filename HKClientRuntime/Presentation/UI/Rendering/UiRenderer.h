#pragma once

#include <string>
#include <vector>

#include "HKClientRuntime/Presentation/UI/Layout/UiLayout.h"
#include "HKClientRuntime/Presentation/UI/Layout/UiRect.h"
#include "HKClientRuntime/Presentation/UI/Rendering/UiTextureCache.h"

/** @brief 描画する被弾方向1つ分の値です。 */
struct UiDamageIndicatorView
{
    float m_angleDegrees = 0.0f; //!< 0で画面上、90で右、180で下です。
    float m_alpha = 1.0f; //!< 0～1の不透明度です。
};

/** @brief 描画するキルログ1行分の値です。 */
struct UiKillFeedLine
{
    std::string m_killerText; //!< 撃破者の表記です。自滅・環境死では空です。
    std::string m_victimText; //!< 倒されたプレイヤーの表記です。
    bool m_isLocalKiller = false; //!< 自分が撃破した行ならtrueです。
    bool m_isLocalVictim = false; //!< 自分が倒された行ならtrueです。
    float m_alpha = 1.0f; //!< 0～1の不透明度です。
};

/** @brief UiRendererへ渡す解決済みHUD値です。 */
struct UiDrawContext
{
    ImVec2 m_screenSize{};
    ImVec2 m_originOffset{};
    float m_topInset = 0.0f; //!< 通信表示のため上端に確保する高さです。
    HUD_STATE m_currentState = HUD_STATE::DISCONNECTED;
    float m_hpFraction = 0.0f;
    float m_reloadFraction = 0.0f;
    std::string m_hpText;
    std::string m_ammoText;
    std::string m_clockText;
    std::string m_centerText;
    std::string m_resultText;
    bool m_isReloadActive = false;
    bool m_isScoreboardVisible = false;
    bool m_usesModeScoreboard = false; //!< 形式専用の表が自前の背景を描く場合はtrueです。
    bool m_isMenuOverlayVisible = false; //!< メニュー表示中は中央の戦闘HUDを隠します。
    float m_hitMarkerIntensity = 0.0f; //!< 0～1のヒットマーカー強度です。0で非表示です。
    bool m_isKillHitMarker = false; //!< 撃破時の強調表示ならtrueです。
    std::vector<UiDamageIndicatorView> m_damageIndicators; //!< 表示中の被弾方向です。
    std::vector<UiKillFeedLine> m_killFeedLines; //!< 新しい順のキルログです。
};

/**
 * @brief UI要素が現在の描画コンテキストで表示対象か確認します。
 * @param[in] _element 判定するUI要素です。
 * @param[in] _context 現在のHUD描画値です。
 * @return 状態マスクとBinding固有条件を満たす場合はtrueを返します。
 */
bool IsUiElementVisible(const UiElement& _element, const UiDrawContext& _context);

/** @brief UiLayoutをImGuiドローリストへ描画します。 */
class UiRenderer final
{
public:
    /** @brief レイアウト内の汎用UI要素を配列順に描画します。 */
    void Draw(const UiLayout& _layout, const UiDrawContext& _context);
    /** @brief 指定ImGuiドローリストへUIを描画します。 */
    void DrawToDrawList(const UiLayout& _layout, const UiDrawContext& _context, ImDrawList& _drawList);
    /** @brief 要素の現在画面上の矩形を解決します。 */
    UiRect ResolveElementRect(const UiLayout& _layout, const UiElement& _element, const UiDrawContext& _context);
    /** @brief 指定画像をキャッシュから外して再読み込み可能にします。 */
    void ReloadTexture(const std::string& _path);
    /** @brief エディタのサムネイル表示用に画像を取得します。 */
    ImTextureRef GetTexturePreview(const std::string& _path);
    /** @brief 全画像リソースを解放します。 */
    void Clear();

private:
    /** @brief 1要素を種別に応じて描画します。 */
    void DrawElement(const UiLayout& _layout, const UiElement& _element, const UiDrawContext& _context, ImDrawList& _drawList);
    /** @brief Sprite要素を通常、回転、9sliceのいずれかで描画します。 */
    void DrawSprite(const UiElement& _element, const UiRect& _rect, UiVector2 _scale, ImU32 _color, ImDrawList& _drawList);
    /** @brief 戦闘フィードバック要素を要素の矩形内へ図形で描画します。 @return 描画を担当した場合はtrueです。 */
    bool DrawFeedbackElement(const UiElement& _element, const UiRect& _rect, const UiDrawContext& _context, float _fontSize, ImDrawList& _drawList);

    UiTextureCache m_textureCache;
};

