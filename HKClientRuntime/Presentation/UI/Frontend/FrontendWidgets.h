#pragma once

#include "99-ThirdParty/Include/imgui/imgui.h"

class ClientAudio;
class UiTextureCache;

/**
 * @brief タイトル・ロビー・メニューで共通に使う見た目と部品です。
 * @note 操作音はここで鳴らし、各画面は部品を並べるだけにします。
 */
namespace FrontendWidgets
{
    /** @brief ボタンの役割です。色と操作音が変わります。 */
    enum class BUTTON_KIND
    {
        PRIMARY, //!< 画面の主操作です。強調色で表示します。
        SECONDARY, //!< 通常の操作です。
        BACK, //!< 戻る・取り消す操作です。戻る音を鳴らします。
    };

    // sRGBバックバッファに渡すリニア値。タイトル、ロビー、試合結果で共用する。
    inline constexpr ImU32 TITLE_GOLD = IM_COL32(255, 125, 23, 255);
    inline constexpr ImU32 TITLE_MUTED = IM_COL32(129, 145, 166, 255);
    inline constexpr ImU32 TITLE_PANEL = IM_COL32(1, 2, 4, 231);

    inline constexpr float TITLE_PRIMARY_HEIGHT = 50.0f;

    /** @brief 強調色です。 */
    inline constexpr ImU32 ACCENT_COLOR = IM_COL32(221, 174, 92, 255);
    /** @brief 補助テキストの色です。 */
    inline constexpr ImU32 MUTED_TEXT_COLOR = IM_COL32(168, 179, 151, 255);
    /** @brief エラーテキストの色です。 */
    inline constexpr ImU32 ERROR_TEXT_COLOR = IM_COL32(240, 126, 96, 255);

    /**
     * @brief 部品が操作音を鳴らす窓口を設定します。
     * @param[in] _audio 操作音を鳴らす窓口です。nullptrで無音にします。
     */
    void SetAudio(ClientAudio* _audio);

    /**
     * @brief メニュー画像を取得するキャッシュを借用します。
     * @param[in] _textures ランタイム所有のキャッシュです。nullptrで図形描画へ戻します。
     */
    void SetTextures(UiTextureCache* _textures);

    /** @brief メニュー用のImGuiスタイルを積みます。PopStyleと対で呼びます。 */
    void PushStyle(bool _isTitleTheme = false);
    /** @brief PushStyleで積んだスタイルを戻します。 */
    void PopStyle();

    /**
     * @brief 画面全体へメニュー背景を描きます。
     * @param[in,out] _drawList 描画先です。
     * @param[in] _position 画面左上です。
     * @param[in] _size 画面の大きさです。
     * @param[in] _timeSeconds 背景の模様を動かす経過秒数です。
     */
    void DrawBackground(ImDrawList& _drawList, ImVec2 _position, ImVec2 _size, float _timeSeconds);

    void DrawLobbyBackground(ImDrawList& _draw, const ImGuiViewport& _viewport);
    void DrawLogo(ImDrawList& _draw, ImVec2 _position, float _width);

    /** @brief 対戦が見えるように画面の端を暗くし、開始前だけロゴを重ねます。 */
    void DrawTitleOverlay(ImDrawList& draw, const ImGuiViewport& viewport, bool isMenuOpen);
    /** @brief 下中央にスタートを描き、クリックが成立したときだけtrueを返します。 */
    bool TitleStartButton(const ImGuiViewport& viewport);
    /** @brief タイトル、ロビー、試合結果のボタンを描き、決定または戻る操作の音を鳴らします。 */
    bool TitleMenuButton(const char* _label, float _width, BUTTON_KIND _kind = BUTTON_KIND::SECONDARY,
        float _height = 0.0f);

    /**
     * @brief 試合画面の上へ半透明の暗幕を描きます。
     * @param[in,out] _drawList 描画先です。
     * @param[in] _position 画面左上です。
     * @param[in] _size 画面の大きさです。
     */
    void DrawDimmer(ImDrawList& _drawList, ImVec2 _position, ImVec2 _size);

    /**
     * @brief 指定の大きさで文字列を描きます。
     * @param[in] _text 描く文字列です。
     * @param[in] _fontSize 文字の大きさです。
     * @param[in] _color 文字色です。
     */
    void Heading(const char* _text, float _fontSize, ImU32 _color = IM_COL32(240, 244, 250, 255));

    /** @brief 補助テキストを描きます。 @param[in] _text 描く文字列です。 @param[in] _color 文字色です。 */
    void Caption(const char* _text, ImU32 _color = MUTED_TEXT_COLOR);

    /** @brief 強調色の短い区切り線を描きます。 @param[in] _width 線の長さです。 */
    void AccentRule(float _width);

    /**
     * @brief 画面中心にカード状の子ウィンドウを開始します。EndCardと対で呼びます。
     * @param[in] _id ImGuiの識別子です。
     * @param[in] _center カードの中心位置(スクリーン座標)です。
     * @param[in] _width カードの幅です。高さは中身に合わせます。
     */
    void BeginCard(const char* _id, ImVec2 _center, float _width, bool _isTitleTheme = false);
    /** @brief BeginCardで開始したカードを終了します。 */
    void EndCard();

    /**
     * @brief メニュー用のボタンを描きます。
     * @param[in] _label 表示文字列です。
     * @param[in] _width ボタンの幅です。
     * @param[in] _kind ボタンの役割です。
     * @param[in] _height 高さです。0以下では通常の高さを使います。
     * @return 押された場合はtrueです。
     */
    bool Button(const char* _label, float _width, BUTTON_KIND _kind = BUTTON_KIND::SECONDARY, float _height = 0.0f);

    /**
     * @brief 0～1の値を百分率で表示するスライダーを描きます。
     * @param[in] _label 左に表示する名前です。
     * @param[in,out] _value 編集する値です。
     * @param[in] _width スライダー全体の幅です。
     * @return 操作を終えて値が確定したフレームにtrueです。
     */
    bool PercentSlider(const char* _label, float* _value, float _width);

    /**
     * @brief 倍率を表示するスライダーを描きます。
     * @param[in] _label 左に表示する名前です。
     * @param[in,out] _value 編集する値です。
     * @param[in] _minimum 下限です。
     * @param[in] _maximum 上限です。
     * @param[in] _width スライダー全体の幅です。
     * @return 操作を終えて値が確定したフレームにtrueです。
     */
    bool ScaleSlider(const char* _label, float* _value, float _minimum, float _maximum, float _width);

    /** @brief 設定タブとキー割り当ての選択状態を表示します。 */
    bool SettingsButton(const char* _label, ImVec2 _size, bool _isHighlighted);

    /**
     * @brief 接続待ちを示す回転する円弧を描きます。
     * @param[in] _radius 半径です。
     * @param[in] _timeSeconds 回転に使う経過秒数です。
     */
    void Spinner(float _radius, float _timeSeconds);
}
