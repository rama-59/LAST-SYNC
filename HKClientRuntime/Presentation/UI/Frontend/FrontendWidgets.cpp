#include "FrontendWidgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "HKClientRuntime/Presentation/Audio/ClientAudio.h"
#include "HKClientRuntime/Presentation/UI/Rendering/UiTextureCache.h"

namespace
{
    constexpr float BUTTON_HEIGHT = 46.0f;
    constexpr float BODY_FONT_SIZE = 18.0f;
    constexpr float CARD_PADDING = 28.0f;
    // Dialog.pngの上下38pxまで装飾があるため、本文はその内側へ配置します。
    constexpr float CARD_VERTICAL_PADDING = 52.0f;
    constexpr int STYLE_COLOR_COUNT = 14;
    constexpr int STYLE_VAR_COUNT = 6;
    // バックバッファはsRGB変換を行うため、タイトルの頂点色にはリニア値を渡す。
    constexpr ImU32 TITLE_HOVER = IM_COL32(255, 163, 35, 255);
    constexpr ImU32 TITLE_INK = IM_COL32(1, 3, 6, 255);

    ClientAudio* s_audio = nullptr;
    UiTextureCache* s_textures = nullptr;
    constexpr const char* FIELD_SIGNAL_PATH = "Data/UI/FieldSignal/";

    /** @brief 画像の四隅を保ちながら指定領域へ拡大します。 */
    void DrawNineSlice(ImDrawList& _drawList, const char* _name, ImVec2 _minimum, ImVec2 _maximum,
        float _sourceWidth, float _sourceHeight, float _left, float _top, float _right, float _bottom)
    {
        if (s_textures == nullptr)
        {
            return;
        }
        const std::string path = std::string(FIELD_SIGNAL_PATH) + _name;
        const ImTextureRef texture = s_textures->GetOrLoad(path);
        if (texture.GetTexID() == ImTextureID_Invalid)
        {
            return;
        }

        const float width = _maximum.x - _minimum.x;
        const float height = _maximum.y - _minimum.y;
        const float scale = (std::min)({ 1.0f, width / (_left + _right), height / (_top + _bottom) });
        const float xs[4] = { _minimum.x, _minimum.x + _left * scale, _maximum.x - _right * scale, _maximum.x };
        const float ys[4] = { _minimum.y, _minimum.y + _top * scale, _maximum.y - _bottom * scale, _maximum.y };
        const float us[4] = { 0.0f, _left / _sourceWidth, 1.0f - _right / _sourceWidth, 1.0f };
        const float vs[4] = { 0.0f, _top / _sourceHeight, 1.0f - _bottom / _sourceHeight, 1.0f };
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                if (xs[column + 1] <= xs[column] || ys[row + 1] <= ys[row])
                {
                    continue;
                }
                _drawList.AddImage(texture, ImVec2(xs[column], ys[row]), ImVec2(xs[column + 1], ys[row + 1]),
                    ImVec2(us[column], vs[row]), ImVec2(us[column + 1], vs[row + 1]));
            }
        }
    }

    /** @brief ボタンの役割と操作状態に対応する画像名を返します。 */
    const char* ButtonImageName(FrontendWidgets::BUTTON_KIND _kind, bool _isDisabled, bool _isActive, bool _isHovered)
    {
        if (_kind == FrontendWidgets::BUTTON_KIND::PRIMARY)
        {
            if (_isDisabled)
            {
                return "PrimaryDisabled.png";
            }
            if (_isActive)
            {
                return "PrimaryPressed.png";
            }
            if (_isHovered)
            {
                return "PrimaryHover.png";
            }
            return "PrimaryNormal.png";
        }
        if (_isDisabled)
        {
            return "SecondaryDisabled.png";
        }
        if (_isActive)
        {
            return "SecondaryPressed.png";
        }
        if (_isHovered)
        {
            return "SecondaryHover.png";
        }
        return "SecondaryNormal.png";
    }

    // ホバー開始時だけ音を鳴らすため、直前のホバー状態を項目IDごとに保持する関数
    void PlayHoverSoundOnEnter()
    {
        ImGuiStorage* storage = ImGui::GetStateStorage();
        const ImGuiID id = ImGui::GetItemID();
        const bool isHovered = ImGui::IsItemHovered();
        const bool wasHovered = storage->GetBool(id, false);
        if (isHovered && !wasHovered && s_audio != nullptr)
        {
            s_audio->PlayUi(GAME_SOUND::UI_HOVER);
        }
        storage->SetBool(id, isHovered);
    }

    // 数値をラベルの右端に置き、ドラッグ中もつまみが数値を隠さないようにする。
    bool DrawSettingSlider(const char* _label, float& _amount, float _minimum, float _maximum,
        float _width, bool _isPercent)
    {
        ImGui::PushID(_label);
        const auto labelPos = ImGui::GetCursorScreenPos();
        ImGui::TextUnformatted(_label);

        ImGui::SetNextItemWidth(_width);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 3});
        ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 10.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, FrontendWidgets::TITLE_GOLD);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32_WHITE);

        auto* draw = ImGui::GetWindowDrawList();
        ImDrawListSplitter layers;
        layers.Split(draw, 2);
        layers.SetCurrentChannel(draw, 1);
        const bool isChanged = ImGui::SliderFloat("##Setting", &_amount, _minimum, _maximum, "",
            ImGuiSliderFlags_AlwaysClamp);
        if (isChanged)
        {
            const float steps = _isPercent ? 1.0f : 100.0f;
            _amount = std::round(_amount * steps) / steps;
        }
        const bool isCommitted = ImGui::IsItemDeactivatedAfterEdit();
        PlayHoverSoundOnEnter();

        // Ctrl+クリックによる数値入力では入力欄の背面に線を引かない。
        const auto lo = ImGui::GetItemRectMin();
        const auto hi = ImGui::GetItemRectMax();
        layers.SetCurrentChannel(draw, 0);
        bool isEditingNumber = false;
        if (ImGui::IsItemActive())
        {
            isEditingNumber = ImGui::GetIO().WantTextInput;
        }
        if (isEditingNumber)
        {
            draw->AddRectFilled(lo, hi, IM_COL32(6, 9, 14, 255));
        }
        else
        {
            const float inset = 2.0f + ImGui::GetStyle().GrabMinSize * 0.5f;
            const float ratio = (_amount - _minimum) / (_maximum - _minimum);
            const float x = std::lerp(lo.x + inset, hi.x - inset, ratio);
            const float y = (lo.y + hi.y) * 0.5f;
            draw->AddRectFilled({lo.x, y - 3}, {hi.x, y + 3}, ImGui::GetColorU32(IM_COL32(24, 32, 42, 255)));
            draw->AddRectFilled({lo.x, y - 3}, {x, y + 3}, ImGui::GetColorU32(FrontendWidgets::TITLE_GOLD));
        }
        layers.Merge(draw);
        char display[32]{};
        std::snprintf(display, sizeof(display), _isPercent ? "%.0f%%" : "x%.2f", _amount);
        draw->AddText({hi.x - ImGui::CalcTextSize(display).x, labelPos.y},
            ImGui::GetColorU32(FrontendWidgets::TITLE_GOLD), display);
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(2);
        ImGui::PopID();
        return isCommitted;
    }
}

void FrontendWidgets::SetAudio(ClientAudio* _audio)
{
    s_audio = _audio;
}

/** @brief ランタイムが所有する画像キャッシュを借用します。 */
void FrontendWidgets::SetTextures(UiTextureCache* _textures)
{
    s_textures = _textures;
}

void FrontendWidgets::PushStyle(bool _isTitleTheme)
{
    ImGui::PushFont(nullptr, BODY_FONT_SIZE);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
    if (_isTitleTheme)
    {
        // 子領域の背景は必要なパネルだけで指定し、スクロール領域を二重に暗くしない。
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(90, 105, 126, 90));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, TITLE_MUTED);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(7, 10, 16, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(14, 20, 30, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(18, 26, 38, 255));
        ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(33, 17, 5, 255));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(52, 27, 8, 255));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(11, 16, 23, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(23, 32, 47, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(37, 45, 60, 255));
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, IM_COL32(255, 125, 23, 90));
    }
    else
    {
        // 画像で枠を描くときは、ImGui標準の背景と枠を透明にして重なりを避けます。
        if (s_textures != nullptr)
        {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(35, 42, 33, 238));
            ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(221, 174, 92, 150));
        }
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(238, 238, 221, 255));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, IM_COL32(126, 133, 113, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(39, 48, 36, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(58, 68, 47, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(72, 82, 56, 255));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ACCENT_COLOR);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32(244, 203, 126, 255));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(57, 68, 50, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(78, 89, 60, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(105, 110, 65, 255));
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, IM_COL32(221, 174, 92, 90));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 12.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 14.0f);
}

void FrontendWidgets::PopStyle()
{
    ImGui::PopStyleVar(STYLE_VAR_COUNT);
    ImGui::PopStyleColor(STYLE_COLOR_COUNT);
    ImGui::PopFont();
}

/** @brief タイトルでは上下、名前入力中は左側にだけ濃いグラデーションを重ねます。 */
void FrontendWidgets::DrawTitleOverlay(ImDrawList& draw, const ImGuiViewport& viewport, bool isMenuOpen)
{
    const auto pos = viewport.Pos;
    const auto size = viewport.Size;
    const float x = pos.x, y = pos.y, w = size.x, h = size.y;
    if (isMenuOpen)
    {
        constexpr ImU32 dark = IM_COL32(0, 1, 3, 252), mid = IM_COL32(1, 2, 5, 240);
        constexpr ImU32 light = IM_COL32(1, 2, 5, 146), clear = IM_COL32(1, 2, 5, 32);
        draw.AddRectFilledMultiColor(pos, {x + w * .27f, y + h}, dark, mid, mid, dark);
        draw.AddRectFilledMultiColor({x + w * .27f, y}, {x + w * .65f, y + h}, mid, light, light, mid);
        draw.AddRectFilledMultiColor({x + w * .65f, y}, {x + w, y + h}, light, clear, clear, light);
        return;
    }
    constexpr ImU32 top = IM_COL32(0, 1, 3, 238), edge = IM_COL32(1, 1, 3, 143);
    constexpr ImU32 clear = IM_COL32(1, 1, 2, 0), bottom = IM_COL32(1, 1, 2, 251);
    draw.AddRectFilledMultiColor(pos, {x + w, y + h * .14f}, top, top, edge, edge);
    draw.AddRectFilledMultiColor({x, y + h * .14f}, {x + w, y + h * .27f}, edge, edge, clear, clear);
    draw.AddRectFilledMultiColor({x, y + h * .70f}, {x + w, y + h * .82f}, clear, clear, edge, edge);
    draw.AddRectFilledMultiColor({x, y + h * .82f}, {x + w, y + h}, edge, edge, bottom, bottom);

    const float width = (std::min)(w * .42f, h * .80f);
    const ImVec2 lo{x + (w - width) * .5f, y + h * .063f};
    DrawLogo(draw, lo, width);
}

void FrontendWidgets::DrawLogo(ImDrawList& _draw, ImVec2 _position, float _width)
{
    constexpr const char* LOGO_PATH = "Data/UI/Title/LastSync.png";
    if (s_textures != nullptr)
    {
        if (s_textures->GetImageSize(LOGO_PATH).m_x > 2.0f)
        {
            const auto logo = s_textures->GetOrLoad(LOGO_PATH);
            const ImVec2 end{_position.x + _width, _position.y + _width * (182.0f / 1260.0f)};
            const float offset = _width * .008f;
            _draw.AddImage(logo, {_position.x, _position.y + offset}, {end.x, end.y + offset},
                {0, 0}, {1, 1}, IM_COL32(1, 2, 4, 245));
            _draw.AddImage(logo, _position, end);
            return;
        }
    }
    ImGui::PushFont(nullptr, _width * .14f);
    _draw.AddText(_position, IM_COL32_WHITE, "LAST SYNC");
    ImGui::PopFont();
}

void FrontendWidgets::DrawLobbyBackground(ImDrawList& _draw, const ImGuiViewport& _viewport)
{
    const auto origin = _viewport.Pos;
    const auto size = _viewport.Size;
    const ImVec2 end{origin.x + size.x, origin.y + size.y};
    _draw.AddRectFilled(origin, end, TITLE_INK);
    if (s_textures == nullptr)
    {
        return;
    }
    // タイトルのリプレイから切り出した静止画を使い、試合用カメラを占有しない。
    constexpr const char* PATH = "Data/UI/Title/CrosswindLobby.png";
    const auto image = s_textures->GetImageSize(PATH);
    if (image.m_x <= 2.0f)
    {
        return;
    }
    const float scale = (std::max)(size.x / image.m_x, size.y / image.m_y);
    if (scale <= 0.0f)
    {
        return;
    }
    const float u = 0.5f * (1.0f - size.x / (scale * image.m_x));
    const float v = 0.5f * (1.0f - size.y / (scale * image.m_y));
    _draw.AddImage(s_textures->GetOrLoad(PATH), origin, end, {u, v}, {1.0f - u, 1.0f - v});
    constexpr ImU32 TOP = IM_COL32(0, 1, 3, 219);
    constexpr ImU32 BOTTOM = IM_COL32(1, 2, 5, 130);
    _draw.AddRectFilledMultiColor(origin, end, TOP, TOP, BOTTOM, BOTTOM);
}

/** @brief 表示サイズに合わせた平行四辺形を描き、押し込みとホバーを色と高さに反映します。 */
bool FrontendWidgets::TitleStartButton(const ImGuiViewport& viewport)
{
    const float scale = (std::min)(viewport.Size.x, viewport.Size.y * (16.0f / 9.0f));
    const float w = std::clamp(scale * .24f, 122.0f, 325.0f);
    const float h = std::clamp(scale * .0585f, 36.0f, 76.0f);
    const float x = viewport.Pos.x + (viewport.Size.x - w) * .5f;
    const float y = viewport.Pos.y + viewport.Size.y * .94f - h;
    const float skew = h * .088f;
    // ボタンの斜辺に合わせ、ポインタの高さにおける左右の境界を使う。
    const float offset = skew * std::clamp(1.0f - 2.0f * (ImGui::GetMousePos().y - y) / h, -1.0f, 1.0f);
    ImGui::SetCursorScreenPos({x + offset, y});
    const bool pressed = ImGui::InvisibleButton("##TitleStart", {w, h});
    PlayHoverSoundOnEnter();
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive() && hovered;
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (pressed && s_audio) s_audio->PlayUi(GAME_SOUND::UI_CLICK);

    auto& draw = *ImGui::GetWindowDrawList();
    const float top = y + (held ? 2.0f : 0.0f);
    const ImVec2 a{x + skew, top}, b{x + w + skew, top}, c{x + w - skew, top + h}, d{x - skew, top + h};
    draw.AddQuadFilled(a, b, {c.x, y + h + 3}, {d.x, y + h + 3}, IM_COL32(84, 28, 3, 255));
    draw.AddQuadFilled(a, b, c, d, hovered ? TITLE_HOVER : TITLE_GOLD);
    draw.AddLine(a, b, IM_COL32(255, 246, 206, 155));
    ImGui::PushFont(nullptr, h * .60f);
    const auto text = ImGui::CalcTextSize("スタート");
    const ImVec2 label{x + (w - text.x) * .5f, top + (h - text.y) * .5f};
    draw.AddText(label, TITLE_INK, "スタート");
    draw.AddText({label.x + 1, label.y}, TITLE_INK, "スタート");
    ImGui::PopFont();
    return pressed;
}

/** @brief 標準ボタンの入力とフォーカスを維持し、文字の背面にタイトルと同じ斜辺を描く。 */
bool FrontendWidgets::TitleMenuButton(const char* _label, float _width, BUTTON_KIND _kind, float _height)
{
    const bool isPrimary = _kind == BUTTON_KIND::PRIMARY;
    float height = _height;
    if (height <= 0.0f)
    {
        height = isPrimary ? TITLE_PRIMARY_HEIGHT : 36.0f;
    }
    ImGui::PushFont(nullptr, height < TITLE_PRIMARY_HEIGHT ? 21.0f : 28.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, isPrimary ? TITLE_INK : IM_COL32_WHITE);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(0, 0, 0, 0));
    auto* draw = ImGui::GetWindowDrawList();
    ImDrawListSplitter layers;
    layers.Split(draw, 2);
    layers.SetCurrentChannel(draw, 1);
    const bool isPressed = ImGui::Button(_label, {_width, height});
    layers.SetCurrentChannel(draw, 0);
    const auto lo = ImGui::GetItemRectMin();
    const auto hi = ImGui::GetItemRectMax();
    const float skew = (hi.y - lo.y) * 0.176f;
    ImU32 fill = isPrimary ? TITLE_GOLD : IM_COL32(6, 9, 14, 230);
    if (ImGui::IsItemActive())
    {
        fill = isPrimary ? IM_COL32(192, 84, 11, 255) : IM_COL32(3, 6, 10, 255);
    }
    else if (ImGui::IsItemHovered())
    {
        fill = isPrimary ? TITLE_HOVER : IM_COL32(18, 25, 36, 255);
    }
    draw->AddQuadFilled({lo.x + skew, lo.y}, {hi.x, lo.y}, {hi.x - skew, hi.y}, {lo.x, hi.y},
        ImGui::GetColorU32(fill));
    layers.Merge(draw);
    ImGui::PopStyleColor(4);
    ImGui::PopFont();
    PlayHoverSoundOnEnter();
    if (isPressed)
    {
        if (s_audio != nullptr)
        {
            s_audio->PlayUi(_kind == BUTTON_KIND::BACK ? GAME_SOUND::UI_BACK : GAME_SOUND::UI_CLICK);
        }
    }
    return isPressed;
}

void FrontendWidgets::DrawBackground(ImDrawList& _drawList, ImVec2 _position, ImVec2 _size, float _timeSeconds)
{
    const ImVec2 maximum(_position.x + _size.x, _position.y + _size.y);
    if (s_textures != nullptr)
    {
        const std::string path = std::string(FIELD_SIGNAL_PATH) + "MenuBackground.png";
        const ImTextureRef texture = s_textures->GetOrLoad(path);
        const UiVector2 imageSize = s_textures->GetImageSize(path);
        if (texture.GetTexID() != ImTextureID_Invalid && imageSize.m_x > 0.0f && imageSize.m_y > 0.0f)
        {
            // 画面を覆う中央トリミングで、16:9以外でも余白を作りません。
            const float scale = (std::max)(_size.x / imageSize.m_x, _size.y / imageSize.m_y);
            const float uvWidth = _size.x / (imageSize.m_x * scale);
            const float uvHeight = _size.y / (imageSize.m_y * scale);
            _drawList.AddImage(texture, _position, maximum,
                ImVec2((1.0f - uvWidth) * 0.5f, (1.0f - uvHeight) * 0.5f),
                ImVec2((1.0f + uvWidth) * 0.5f, (1.0f + uvHeight) * 0.5f));
            // 左側の見出しとボタンの読みやすさを保ちます。
            const ImVec2 shadowEnd(_position.x + _size.x * 0.62f, maximum.y);
            _drawList.AddRectFilledMultiColor(_position, shadowEnd,
                IM_COL32(9, 14, 11, 204), IM_COL32(9, 14, 11, 0),
                IM_COL32(9, 14, 11, 0), IM_COL32(9, 14, 11, 204));
            _drawList.AddRectFilled(_position, ImVec2(_position.x + 4.0f, maximum.y), ACCENT_COLOR);
            return;
        }
    }
    _drawList.AddRectFilledMultiColor(_position, maximum,
        IM_COL32(31, 41, 31, 255), IM_COL32(50, 54, 35, 255),
        IM_COL32(16, 24, 19, 255), IM_COL32(19, 27, 20, 255));

    // ゆっくり流れる斜めの細線で、静止画に見えないようにします。
    constexpr float STRIPE_SPACING = 64.0f;
    const float offset = std::fmod(_timeSeconds * 12.0f, STRIPE_SPACING);
    _drawList.PushClipRect(_position, maximum, true);
    for (float x = -_size.y - STRIPE_SPACING + offset; x < _size.x; x += STRIPE_SPACING)
    {
        _drawList.AddLine(
            ImVec2(_position.x + x, maximum.y),
            ImVec2(_position.x + x + _size.y, _position.y),
            IM_COL32(255, 255, 255, 9), 1.0f);
    }
    _drawList.PopClipRect();

    // 左端の強調帯と下端の影です。
    _drawList.AddRectFilled(_position, ImVec2(_position.x + 6.0f, maximum.y), ACCENT_COLOR);
    _drawList.AddRectFilledMultiColor(
        ImVec2(_position.x, maximum.y - _size.y * 0.35f), maximum,
        IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
        IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 150));
}

void FrontendWidgets::DrawDimmer(ImDrawList& _drawList, ImVec2 _position, ImVec2 _size)
{
    _drawList.AddRectFilled(_position, ImVec2(_position.x + _size.x, _position.y + _size.y), IM_COL32(10, 15, 11, 160));
}

void FrontendWidgets::Heading(const char* _text, float _fontSize, ImU32 _color)
{
    ImGui::PushFont(nullptr, _fontSize);
    ImGui::PushStyleColor(ImGuiCol_Text, _color);
    ImGui::TextUnformatted(_text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void FrontendWidgets::Caption(const char* _text, ImU32 _color)
{
    ImGui::PushStyleColor(ImGuiCol_Text, _color);
    ImGui::TextWrapped("%s", _text);
    ImGui::PopStyleColor();
}

void FrontendWidgets::AccentRule(float _width)
{
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(cursor, ImVec2(cursor.x + _width, cursor.y + 3.0f), ACCENT_COLOR, 1.5f);
    ImGui::Dummy(ImVec2(_width, 6.0f));
}

/** @brief 装飾と本文の余白を確保し、画面内の高さでカードを開始します。 */
void FrontendWidgets::BeginCard(const char* _id, ImVec2 _center, float _width, bool _isTitleTheme)
{
    // 高さは中身で決まるため、前フレームの高さでセンタリングします。
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID heightKey = ImGui::GetID(_id);
    const float lastHeight = storage->GetFloat(heightKey, 320.0f);
    ImGui::SetCursorScreenPos(ImVec2(_center.x - _width * 0.5f, _center.y - lastHeight * 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(_width, 0.0f),
        ImVec2(_width, (std::max)(160.0f, ImGui::GetMainViewport()->WorkSize.y - 32.0f)));
    // タイトル配色のパネルは上下に装飾がないため、狭い画面でも操作欄に高さを残す。
    const float verticalPadding = _isTitleTheme ? 22.0f : CARD_VERTICAL_PADDING;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(CARD_PADDING, verticalPadding));
    ImDrawList* background = ImGui::GetWindowDrawList();
    ImGui::BeginChild(_id, ImVec2(_width, 0.0f),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_None);
    storage->SetFloat(heightKey, ImGui::GetWindowHeight());
    if (_isTitleTheme)
    {
        const auto position = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        background->AddRectFilled(position, {position.x + size.x, position.y + size.y}, TITLE_PANEL);
        background->AddRectFilled(position, {position.x + size.x, position.y + 3.0f}, TITLE_GOLD);
    }
    else if (s_textures != nullptr)
    {
        const ImVec2 position = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        // 親へ背景を描くことで、子のスクロールバーより後ろへ配置します。
        DrawNineSlice(*background, "Dialog.png", position,
            ImVec2(position.x + size.x, position.y + size.y), 768.0f, 480.0f, 96.0f, 64.0f, 96.0f, 64.0f);
    }
    // スクロール中も本文・操作領域を装飾線から離します。
    const ImVec2 position = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    ImGui::PushClipRect(ImVec2(position.x, position.y + verticalPadding),
        ImVec2(position.x + size.x, position.y + size.y - verticalPadding), true);
}

/** @brief カード本文のクリップと子ウィンドウを終了します。 */
void FrontendWidgets::EndCard()
{
    ImGui::PopClipRect();
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

/** @brief 画像・操作音付きボタンを描きます。 @param[in] _label 表示名です。 @param[in] _width 幅です。 @param[in] _kind 役割です。 @param[in] _height 高さです。0以下で通常値です。 @return 押された場合はtrueです。 */
bool FrontendWidgets::Button(const char* _label, float _width, BUTTON_KIND _kind, float _height)
{
    const bool isPrimary = _kind == BUTTON_KIND::PRIMARY;
    if (s_textures == nullptr)
    {
        if (isPrimary)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(88, 100, 58, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(128, 130, 67, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ACCENT_COLOR);
        }
    }
    else
    {
        // 標準Buttonに入力・フォーカス描画を任せ、背景だけをPNGへ差し替えます。
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(0, 0, 0, 0));
    }
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImDrawListSplitter splitter;
    if (s_textures != nullptr)
    {
        splitter.Split(drawList, 2);
        splitter.SetCurrentChannel(drawList, 1);
    }
    const bool isPressed = ImGui::Button(_label, ImVec2(_width, _height > 0.0f ? _height : BUTTON_HEIGHT));
    if (s_textures != nullptr)
    {
        const bool isDisabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
        const bool isActive = ImGui::IsItemActive();
        const bool isHovered = ImGui::IsItemHovered();
        const ImVec2 minimum = ImGui::GetItemRectMin();
        const ImVec2 maximum = ImGui::GetItemRectMax();
        splitter.SetCurrentChannel(drawList, 0);
        DrawNineSlice(*drawList, ButtonImageName(_kind, isDisabled, isActive, isHovered),
            minimum, maximum, 512.0f, 96.0f, 64.0f, 38.0f, 64.0f, 38.0f);
        splitter.Merge(drawList);
    }
    if (s_textures != nullptr || isPrimary)
    {
        ImGui::PopStyleColor(3);
    }
    // 無効化中のボタンはIsItemHoveredがfalseになるため、ホバー音も鳴りません。
    PlayHoverSoundOnEnter();
    if (isPressed && s_audio != nullptr)
    {
        if (_kind == BUTTON_KIND::BACK)
        {
            s_audio->PlayUi(GAME_SOUND::UI_BACK);
        }
        else
        {
            s_audio->PlayUi(GAME_SOUND::UI_CLICK);
        }
    }
    return isPressed;
}

bool FrontendWidgets::PercentSlider(const char* _label, float* _value, float _width)
{
    float percent = *_value * 100.0f;
    const bool isCommitted = DrawSettingSlider(_label, percent, 0.0f, 100.0f, _width, true);
    if (ImGui::IsItemEdited())
    {
        *_value = percent / 100.0f;
    }
    return isCommitted;
}

bool FrontendWidgets::ScaleSlider(const char* _label, float* _value, float _minimum, float _maximum, float _width)
{
    return DrawSettingSlider(_label, *_value, _minimum, _maximum, _width, false);
}

bool FrontendWidgets::SettingsButton(const char* _label, ImVec2 _size, bool _isHighlighted)
{
    if (_isHighlighted)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, TITLE_GOLD);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, TITLE_HOVER);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, TITLE_GOLD);
        ImGui::PushStyleColor(ImGuiCol_Text, TITLE_INK);
    }
    const bool isPressed = ImGui::Button(_label, _size);
    if (_isHighlighted)
    {
        ImGui::PopStyleColor(4);
    }
    PlayHoverSoundOnEnter();
    if (isPressed)
    {
        if (s_audio != nullptr)
        {
            s_audio->PlayUi(GAME_SOUND::UI_CLICK);
        }
    }
    return isPressed;
}

void FrontendWidgets::Spinner(float _radius, float _timeSeconds)
{
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const ImVec2 center(cursor.x + _radius, cursor.y + _radius);
    const float start = _timeSeconds * 6.0f;
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->PathArcTo(center, _radius, start, start + 4.2f, 32);
    drawList->PathStroke(ACCENT_COLOR, ImDrawFlags_None, 3.0f);
    ImGui::Dummy(ImVec2(_radius * 2.0f, _radius * 2.0f));
}
