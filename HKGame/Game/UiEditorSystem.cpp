#include "UiEditorSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstring>
#include <format>
#include <filesystem>
#include <utility>

#include "HKGameShared/World/AmmoTuning.h"
#include "08-Platform/DataPathResolver.h"
#include "HKGameShared/World/PlayerState.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKClientRuntime/Presentation/UI/Layout/UiLayoutSerializer.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

namespace
{
    bool IsSameLayoutFile(const std::string& _first, const std::string& _second)
    {
        if (_first == _second)
        {
            return true;
        }
        // 絶対パス・相対パス・大文字小文字が違っても、同じ保存先なら同じファイルです。
        std::error_code error;
        return std::filesystem::equivalent(
            DataPathResolver::Resolve(_first), DataPathResolver::Resolve(_second), error);
    }

    constexpr std::array<const char*, 4> ELEMENT_TYPES{ "スプライト", "パネル", "テキスト", "バー" };
    constexpr std::array<const char*, 9> ANCHORS{ "左上", "上中央", "右上", "左中央", "中央", "右中央", "左下", "下中央", "右下" };
    constexpr std::array<const char*, 14> BINDINGS{ "なし", "HP割合", "HP数値", "弾薬数", "リロード割合", "マッチ時計", "中央ステータス", "試合結果", "クロスヘア", "スコアボードアンカー", "ヒットマーカー", "被弾方向", "キルログ", "全画面背景" };
    constexpr std::array<const char*, 4> SCALE_MODES{ "幅に合わせる", "高さに合わせる", "引き伸ばす", "ピクセル等倍" };
    constexpr std::array<const char*, 8> PREVIEW_STATES{ "実際の状態", "生存", "死亡", "試合終了", "試合待機", "接続中", "切断", "観戦" };
    constexpr std::array<const char*, 7> HUD_STATES{ "切断##Disconnected", "接続中##Connecting", "試合待機##WaitingForMatch", "生存##Alive", "死亡##Dead", "試合終了##MatchEnded", "観戦##Spectating" };

    /** @brief UI要素種別の保存値をエディター表示用文字列へ変換します。 @param[in] _type 表示対象のUI要素種別です。 @return 日本語表示名です。 */
    const char* GetElementTypeLabel(UI_ELEMENT_TYPE _type)
    {
        switch (_type)
        {
        case UI_ELEMENT_TYPE::SPRITE: return "スプライト";
        case UI_ELEMENT_TYPE::PANEL: return "パネル";
        case UI_ELEMENT_TYPE::TEXT: return "テキスト";
        case UI_ELEMENT_TYPE::BAR: return "バー";
        default: return "不明";
        }
    }

    /** @brief HUD状態をUIの選択番号へ変換します。 */
    HUD_STATE PreviewIndexToState(int _index)
    {
        constexpr std::array states{ HUD_STATE::ALIVE, HUD_STATE::DEAD, HUD_STATE::MATCH_ENDED,
            HUD_STATE::WAITING_FOR_MATCH, HUD_STATE::CONNECTING, HUD_STATE::DISCONNECTED, HUD_STATE::SPECTATING };
        return states[static_cast<std::size_t>(std::clamp(_index - 1, 0, static_cast<int>(states.size()) - 1))];
    }

    /** @brief UI要素種別を列挙順の値へ変換します。 */
    UI_ELEMENT_TYPE IndexToType(int _index)
    {
        return static_cast<UI_ELEMENT_TYPE>(std::clamp(_index, 0, 3));
    }

    /** @brief 文字列を固定長ImGui入力へ渡し変更を反映します。 */
    bool InputString(const char* _label, std::string& _value, std::size_t _capacity = 260)
    {
        std::array<char, 512> buffer{};
        const std::size_t actualCapacity = (std::min)(_capacity, buffer.size());
        strncpy_s(buffer.data(), actualCapacity, _value.c_str(), _TRUNCATE);
        if (!ImGui::InputText(_label, buffer.data(), actualCapacity))
        {
            return false;
        }
        _value = buffer.data();
        return true;
    }
}

/** @brief UIエディタを生成します。 */
UiEditorSystem::UiEditorSystem(ClientRuntime& _runtime, std::string _layoutFilePath)
    : m_runtime(_runtime), m_layoutFilePath(std::move(_layoutFilePath))
{}

/** @brief レイアウトを読み込み、編集状態を準備します。 */
bool UiEditorSystem::Initialize()
{
    // 別の編集モードから戻った場合は、未保存の内容をファイルで上書きしません。
    if (m_isInitialized)
    {
        RefreshLayoutFiles();
        return m_hasSavedLayout;
    }
    m_isInitialized = true;
    const bool isLoaded = UiLayoutSerializer::Load(m_layoutFilePath, m_layout);
    m_hasSavedLayout = isLoaded;
    m_saveAsFilePath = m_layoutFilePath;
    RefreshLayoutFiles();
    if (!isLoaded)
    {
        m_layout = UiLayout{};
    }
    m_revertLayout = m_layout;
    m_history.Clear();
    if (m_layout.m_elements.empty())
    {
        m_selectedIndex = -1;
    }
    else
    {
        m_selectedIndex = 0;
    }
    if (isLoaded)
    {
        m_statusMessage = "レイアウトを読み込みました。";
    }
    else
    {
        m_statusMessage = "新規レイアウトです。保存するとファイルを作成します。";
    }
    return isLoaded;
}

/** @brief プレビュー差し込みを解除します。 */
void UiEditorSystem::Shutdown()
{
    HudSystem& hud = m_runtime.GetHudSystem();
    hud.EndEditSession();
    m_pendingLayout.reset();
    m_pendingLayoutPath.clear();
    m_gizmo.CancelDrag();
    m_isPropertyEditing = false;
}

/** @brief UI編集パネルと選択ガイドを描画します。 */
void UiEditorSystem::RenderGui()
{
    HudSystem& hud = m_runtime.GetHudSystem();
    hud.BeginEditSession(&m_layout);
    // 「実際の状態」ではプレビューによる状態の上書きを解除します。
    if (m_previewStateIndex == 0)
    {
        hud.SetForcedState(std::nullopt);
    }
    else
    {
        hud.SetForcedState(std::optional<HUD_STATE>(PreviewIndexToState(m_previewStateIndex)));
    }
    hud.SetMockValues(m_mock);
    // 確認ダイアログの操作中に、背面の要素へショートカットやドラッグを適用しません。
    if (!m_pendingLayout)
    {
        HandleHistoryShortcuts();
        UpdateViewportManipulation();
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport != nullptr)
    {
        constexpr float WINDOW_MARGIN = 32.0f;
        const float maximumWidth = (std::max)(720.0f, viewport->WorkSize.x - WINDOW_MARGIN);
        ImGui::SetNextWindowSize(ImVec2((std::min)(1040.0f, maximumWidth), 760.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(
            ImVec2(720.0f, 420.0f),
            ImVec2(maximumWidth, (std::max)(420.0f, viewport->WorkSize.y - 180.0f)));
    }
    ImGui::Begin("UIエディタ##UiEditor");
    RenderLayoutSelector();
    ImGui::BeginDisabled(m_pendingLayout.has_value());
    InputString("レイアウト名##LayoutName", m_layout.m_name, 128);
    ImGui::DragFloat2("基準解像度##ReferenceResolution", &m_layout.m_referenceResolution.m_x, 1.0f, 1.0f, 8192.0f);
    int scaleMode = static_cast<int>(m_layout.m_scaleMode);
    if (ImGui::Combo("スケールモード##ScaleMode", &scaleMode, SCALE_MODES.data(), static_cast<int>(SCALE_MODES.size())))
    {
        m_layout.m_scaleMode = static_cast<UI_SCALE_MODE>(scaleMode);
    }
    ImGui::Combo("プレビュー状態##PreviewState", &m_previewStateIndex, PREVIEW_STATES.data(), static_cast<int>(PREVIEW_STATES.size()));
    ImGui::Checkbox("ガイド##Guides", &m_areGuidesVisible);
    ImGui::SameLine();
    ImGui::Checkbox("スナップ##Snap", &m_isSnapEnabled);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::DragFloat("グリッド##Grid", &m_gridSize, 1.0f, 1.0f, 128.0f);

    if (ImGui::CollapsingHeader("モック値##MockValues"))
    {
        ImGui::SliderInt("HP##MockHp", &m_mock.m_hp, 0, 100);
        ImGui::SliderInt("弾薬##MockAmmo", &m_mock.m_ammo, 0, 30);
        ImGui::Checkbox("リロード中##MockReloading", &m_mock.m_isReloading);
        ImGui::SliderFloat("リロード割合##MockReloadFraction", &m_mock.m_reloadFraction, 0.0f, 1.0f);
        int clockSeconds = static_cast<int>(m_mock.m_clockMilliseconds / 1000U);
        if (ImGui::SliderInt("時計(秒)##MockClockSeconds", &clockSeconds, 0, 300))
        {
            m_mock.m_clockMilliseconds = static_cast<std::uint32_t>(clockSeconds) * 1000U;
        }
        InputString("中央テキスト##MockCenterText", m_mock.m_centerText, 128);
        InputString("結果テキスト##MockResultText", m_mock.m_resultText, 128);
        ImGui::Checkbox("戦闘フィードバック見本##MockCombatFeedback", &m_mock.m_showCombatFeedback);
    }

    ImGui::Separator();
    ImGui::Combo("追加種別##AddType", &m_addTypeIndex, ELEMENT_TYPES.data(), static_cast<int>(ELEMENT_TYPES.size()));
    if (ImGui::Button("追加##AddElement"))
    {
        AddElement(IndexToType(m_addTypeIndex));
    }
    ImGui::SameLine();
    if (ImGui::Button("複製##DuplicateElement"))
    {
        DuplicateSelected();
    }
    ImGui::SameLine();
    if (ImGui::Button("削除##DeleteElement"))
    {
        DeleteSelected();
    }
    ImGui::SameLine();
    if (ImGui::Button("上へ##MoveElementUp"))
    {
        MoveSelected(-1);
    }
    ImGui::SameLine();
    if (ImGui::Button("下へ##MoveElementDown"))
    {
        MoveSelected(1);
    }

    ImGui::BeginChild("UiElementList", ImVec2(260.0f, 0.0f), true);
    for (std::size_t index = 0; index < m_layout.m_elements.size(); ++index)
    {
        const UiElement& element = m_layout.m_elements[index];
        const std::string label = std::format("{} [{}]##{}", element.m_name, GetElementTypeLabel(element.m_type), index);
        if (ImGui::Selectable(label.c_str(), m_selectedIndex == static_cast<int>(index)))
        {
            m_selectedIndex = static_cast<int>(index);
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    const UiLayout beforeProperties = m_layout;
    ImGui::BeginGroup();
    // ImGuiの項目名は入力欄の右側へ描かれるため、末尾にラベル専用幅を必ず残します。
    // 負の幅指定により、ウィンドウをリサイズしても残り領域へ入力欄が追従します。
    constexpr float PROPERTY_LABEL_WIDTH = 150.0f;
    ImGui::PushItemWidth(-PROPERTY_LABEL_WIDTH);
    RenderSelectedProperties();
    ImGui::PopItemWidth();
    ImGui::EndGroup();
    const bool isPropertyEditing = ImGui::IsAnyItemActive();
    // 入力値が変わる各フレームではなく、編集を始めた時点だけを記録します。
    if (!m_pendingLayout && isPropertyEditing && !m_isPropertyEditing)
    {
        m_history.Push(beforeProperties);
    }
    m_isPropertyEditing = isPropertyEditing;
    if (!m_pendingLayout)
    {
        ApplyNudge();
    }
    ImGui::EndDisabled();
    RenderLayoutChangeConfirmation();
    ImGui::End();

    DrawGuides();
}

bool UiEditorSystem::HasUnsavedChanges() const
{
    return !m_hasSavedLayout || m_layout != m_revertLayout;
}

void UiEditorSystem::ResetLayoutEditing()
{
    m_history.Clear();
    m_gizmo.CancelDrag();
    m_isPropertyEditing = false;
    m_selectedIndex = -1;
    if (!m_layout.m_elements.empty())
    {
        m_selectedIndex = 0;
    }
}

void UiEditorSystem::RefreshLayoutFiles()
{
    const std::filesystem::path root = DataPathResolver::Resolve("Data/UI");
    std::vector<std::string> files;
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(root, error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end)
    {
        const auto& entry = *iterator;
        std::string extension = entry.path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char _character)
        {
            return static_cast<char>(std::tolower(_character));
        });
        if (entry.is_regular_file(error) && extension == ".hkui")
        {
            const auto relative = entry.path().lexically_relative(root);
            files.push_back((std::filesystem::path("Data/UI") / relative).generic_string());
        }
        if (!error)
        {
            iterator.increment(error);
        }
    }
    if (error)
    {
        // 一覧を最後まで読めなかった場合は、前回の候補と編集中の内容を残します。
        m_layoutListError = "レイアウト一覧を更新できませんでした。Data/UIを確認してください。";
        return;
    }
    std::sort(files.begin(), files.end());
    m_layoutFiles = std::move(files);
    m_layoutListError.clear();
}

bool UiEditorSystem::SaveLayout(const std::string& _path)
{
    if (_path.empty() || !UiLayoutSerializer::Save(_path, m_layout))
    {
        m_statusMessage = "保存に失敗しました。編集中の内容と保存先は変更していません。";
        return false;
    }
    m_layoutFilePath = _path;
    m_saveAsFilePath = _path;
    m_revertLayout = m_layout;
    m_hasSavedLayout = true;
    m_statusMessage = "レイアウトを保存しました。";
    RefreshLayoutFiles();
    return true;
}

void UiEditorSystem::RequestLayoutChange(const std::string& _path)
{
    UiLayout candidate;
    if (!UiLayoutSerializer::Load(_path, candidate))
    {
        // 読み込み先が壊れていても、現在のプレビュー・保存先・Undo履歴はそのままです。
        m_statusMessage = "読み込みに失敗しました。現在のレイアウトを保持します。";
        return;
    }
    m_pendingLayout = std::move(candidate);
    m_pendingLayoutPath = _path;
    if (!HasUnsavedChanges())
    {
        ConfirmLayoutChange(false);
    }
}

bool UiEditorSystem::ConfirmLayoutChange(bool _saveChanges)
{
    if (!m_pendingLayout)
    {
        return false;
    }
    if (_saveChanges && !SaveLayout(m_layoutFilePath))
    {
        // 保存できるまで切り替えず、破棄かキャンセルも選び直せるようにします。
        return false;
    }
    // 同じファイルの再読み込みで保存した場合は、古い読込候補へ戻さず保存内容を使います。
    if (_saveChanges && IsSameLayoutFile(m_pendingLayoutPath, m_layoutFilePath))
    {
        m_pendingLayout = m_layout;
    }
    m_layout = std::move(*m_pendingLayout);
    m_pendingLayout.reset();
    m_layoutFilePath = std::move(m_pendingLayoutPath);
    m_saveAsFilePath = m_layoutFilePath;
    m_revertLayout = m_layout;
    m_hasSavedLayout = true;
    ResetLayoutEditing();
    m_statusMessage = "レイアウトを切り替えました。";
    return true;
}

void UiEditorSystem::RenderLayoutSelector()
{
    ImGui::BeginDisabled(m_pendingLayout.has_value());
    ImGui::TextUnformatted("編集中のレイアウト");
    ImGui::SetNextItemWidth(-150.0f);
    if (ImGui::BeginCombo("レイアウト##LayoutFile", m_layoutFilePath.c_str()))
    {
        for (const std::string& path : m_layoutFiles)
        {
            const bool isSelected = IsSameLayoutFile(path, m_layoutFilePath);
            if (ImGui::Selectable(path.c_str(), isSelected) && !isSelected)
            {
                RequestLayoutChange(path);
            }
        }
        if (m_layoutFiles.empty())
        {
            ImGui::TextDisabled("Data/UIに.hkuiファイルがありません。");
        }
        ImGui::EndCombo();
    }
    if (HasUnsavedChanges())
    {
        ImGui::TextUnformatted("* 未保存の変更があります");
    }
    if (ImGui::Button("一覧を更新##RefreshLayouts"))
    {
        RefreshLayoutFiles();
    }
    ImGui::SameLine();
    if (ImGui::Button("保存##SaveLayout"))
    {
        SaveLayout(m_layoutFilePath);
    }
    ImGui::SameLine();
    if (ImGui::Button("再読み込み##ReloadLayout"))
    {
        RequestLayoutChange(m_layoutFilePath);
    }
    ImGui::SameLine();
    if (ImGui::Button("変更を破棄##RevertLayout"))
    {
        // 保存済みの基準へ戻した後でUndoが別の編集を復活させないよう、履歴も区切ります。
        m_layout = m_revertLayout;
        ResetLayoutEditing();
        m_statusMessage = "未保存の変更を破棄しました。";
    }
    if (ImGui::TreeNode("別名で保存##SaveLayoutAs"))
    {
        InputString("保存先##SaveLayoutAsPath", m_saveAsFilePath);
        ImGui::TextWrapped("Data/UI内に.hkuiで保存すると一覧へ追加されます。既存ファイルは上書きされます。");
        if (ImGui::Button("この保存先へ保存##SaveLayoutAsButton"))
        {
            SaveLayout(m_saveAsFilePath);
        }
        ImGui::TreePop();
    }
    ImGui::EndDisabled();
    // 保存や切り替えの成功表示で、一覧の取得失敗を隠さないよう別に表示します。
    if (!m_layoutListError.empty())
    {
        ImGui::TextWrapped("%s", m_layoutListError.c_str());
    }
    ImGui::TextWrapped("%s", m_statusMessage.c_str());
    ImGui::Separator();
}

void UiEditorSystem::RenderLayoutChangeConfirmation()
{
    if (m_pendingLayout)
    {
        ImGui::OpenPopup("未保存のレイアウト##ConfirmLayoutChange");
    }
    ImGui::SetNextWindowSize(ImVec2(520.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("未保存のレイアウト##ConfirmLayoutChange", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("切り替える前に、現在の編集を保存しますか？");
        ImGui::TextWrapped("現在: %s", m_layoutFilePath.c_str());
        ImGui::TextWrapped("切替先: %s", m_pendingLayoutPath.c_str());
        if (ImGui::Button("保存して切り替え"))
        {
            if (ConfirmLayoutChange(true))
            {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("破棄して切り替え"))
        {
            ConfirmLayoutChange(false);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("キャンセル"))
        {
            m_pendingLayout.reset();
            m_pendingLayoutPath.clear();
            m_statusMessage = "切り替えを中止しました。現在の編集を保持します。";
            ImGui::CloseCurrentPopup();
        }
        ImGui::TextWrapped("%s", m_statusMessage.c_str());
        ImGui::EndPopup();
    }
}

/** @brief 指定種別の要素を末尾へ追加します。 */
void UiEditorSystem::AddElement(UI_ELEMENT_TYPE _type)
{
    m_history.Push(m_layout);
    UiElement element;
    element.m_type = _type;
    element.m_name = std::format("{}_{}", ToString(_type), m_layout.m_elements.size() + 1);
    element.m_anchor = UI_ANCHOR::CENTER;
    element.m_pivot = { 0.5f, 0.5f };
    element.m_size = { 200.0f, 60.0f };
    element.m_text = "TEXT";
    m_layout.m_elements.push_back(std::move(element));
    m_selectedIndex = static_cast<int>(m_layout.m_elements.size()) - 1;
}

/** @brief 選択中の要素を複製します。 */
void UiEditorSystem::DuplicateSelected()
{
    if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_layout.m_elements.size())
    {
        return;
    }
    m_history.Push(m_layout);
    UiElement copy = m_layout.m_elements[static_cast<std::size_t>(m_selectedIndex)];
    copy.m_name += "_copy";
    copy.m_offset.m_x += 16.0f;
    copy.m_offset.m_y += 16.0f;
    m_layout.m_elements.insert(m_layout.m_elements.begin() + m_selectedIndex + 1, std::move(copy));
    ++m_selectedIndex;
}

/** @brief 選択中の要素を削除します。 */
void UiEditorSystem::DeleteSelected()
{
    if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_layout.m_elements.size())
    {
        return;
    }
    m_history.Push(m_layout);
    m_layout.m_elements.erase(m_layout.m_elements.begin() + m_selectedIndex);
    // 末尾の要素を消した場合は、残った最後の要素へ選択を戻します。
    if (m_layout.m_elements.empty())
    {
        m_selectedIndex = -1;
    }
    else
    {
        m_selectedIndex = (std::min)(m_selectedIndex, static_cast<int>(m_layout.m_elements.size()) - 1);
    }
}

/** @brief 選択要素を描画順で上下へ移動します。 */
void UiEditorSystem::MoveSelected(int _direction)
{
    const int target = m_selectedIndex + _direction;
    if (m_selectedIndex < 0 || target < 0 || target >= static_cast<int>(m_layout.m_elements.size()))
    {
        return;
    }
    m_history.Push(m_layout);
    std::swap(m_layout.m_elements[static_cast<std::size_t>(m_selectedIndex)], m_layout.m_elements[static_cast<std::size_t>(target)]);
    m_selectedIndex = target;
}

/** @brief 選択要素の共通・種別固有プロパティを描画します。 */
void UiEditorSystem::RenderSelectedProperties()
{
    if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_layout.m_elements.size())
    {
        ImGui::TextUnformatted("編集する要素を選択してください。");
        return;
    }
    UiElement& element = m_layout.m_elements[static_cast<std::size_t>(m_selectedIndex)];
    InputString("名前##ElementName", element.m_name, 128);
    ImGui::Text("種別: %s", GetElementTypeLabel(element.m_type));
    int anchor = static_cast<int>(element.m_anchor);
    if (ImGui::Combo("アンカー##ElementAnchor", &anchor, ANCHORS.data(), static_cast<int>(ANCHORS.size())))
    {
        element.m_anchor = static_cast<UI_ANCHOR>(anchor);
    }
    ImGui::DragFloat2("基準点##ElementPivot", &element.m_pivot.m_x, 0.01f, 0.0f, 1.0f);
    ImGui::DragFloat2("オフセット##ElementOffset", &element.m_offset.m_x, 1.0f);
    ImGui::DragFloat2("サイズ##ElementSize", &element.m_size.m_x, 1.0f, 0.0f, 8192.0f);
    ImGui::DragFloat("スケール##ElementScale", &element.m_scale, 0.01f, 0.01f, 100.0f);
    ImGui::DragFloat("回転##ElementRotation", &element.m_rotationDegrees, 1.0f);
    const int anchorIndex = static_cast<int>(element.m_anchor);
    const auto setHorizontalAlignment = [&](int _column)
    {
        element.m_anchor = static_cast<UI_ANCHOR>((anchorIndex / 3) * 3 + _column);
        if (_column == 0)
        {
            element.m_pivot.m_x = 0.0f;
        }
        else if (_column == 1)
        {
            element.m_pivot.m_x = 0.5f;
        }
        else
        {
            element.m_pivot.m_x = 1.0f;
        }
        element.m_offset.m_x = 0.0f;
    };
    const auto setVerticalAlignment = [&](int _row)
    {
        element.m_anchor = static_cast<UI_ANCHOR>(_row * 3 + (anchorIndex % 3));
        if (_row == 0)
        {
            element.m_pivot.m_y = 0.0f;
        }
        else if (_row == 1)
        {
            element.m_pivot.m_y = 0.5f;
        }
        else
        {
            element.m_pivot.m_y = 1.0f;
        }
        element.m_offset.m_y = 0.0f;
    };
    if (ImGui::Button("左##AlignLeft"))
    {
        setHorizontalAlignment(0);
    }
    ImGui::SameLine();
    if (ImGui::Button("中央##AlignHCenter"))
    {
        setHorizontalAlignment(1);
    }
    ImGui::SameLine();
    if (ImGui::Button("右##AlignRight"))
    {
        setHorizontalAlignment(2);
    }
    if (ImGui::Button("上##AlignTop"))
    {
        setVerticalAlignment(0);
    }
    ImGui::SameLine();
    if (ImGui::Button("中央##AlignVCenter"))
    {
        setVerticalAlignment(1);
    }
    ImGui::SameLine();
    if (ImGui::Button("下##AlignBottom"))
    {
        setVerticalAlignment(2);
    }
    ImGui::ColorEdit4("色##ElementTint", &element.m_tint.m_x);
    ImGui::SliderFloat("不透明度##ElementOpacity", &element.m_opacity, 0.0f, 1.0f);
    int binding = static_cast<int>(element.m_binding);
    if (ImGui::Combo("バインディング##ElementBinding", &binding, BINDINGS.data(), static_cast<int>(BINDINGS.size())))
    {
        element.m_binding = static_cast<UI_BINDING>(binding);
    }
    if (ImGui::TreeNode("表示状態##VisibleStates"))
    {
        for (std::size_t index = 0; index < HUD_STATES.size(); ++index)
        {
            const std::uint32_t bit = 1U << static_cast<unsigned int>(index);
            bool isVisible = (element.m_visibleStateMask & bit) != 0;
            if (ImGui::Checkbox(HUD_STATES[index], &isVisible))
            {
                if (isVisible)
                {
                    element.m_visibleStateMask |= bit;
                }
                else
                {
                    element.m_visibleStateMask &= ~bit;
                }
            }
        }
        ImGui::TreePop();
    }

    if (element.m_type == UI_ELEMENT_TYPE::SPRITE)
    {
        InputString("テクスチャパス##TexturePath", element.m_texturePath);
        if (ImGui::Button("テクスチャを再読み込み##ReloadTexture"))
        {
            m_runtime.GetHudSystem().GetUiRenderer().ReloadTexture(element.m_texturePath);
        }
        const ImTextureRef preview = m_runtime.GetHudSystem().GetUiRenderer().GetTexturePreview(element.m_texturePath);
        if (preview.GetTexID() != ImTextureID_Invalid)
        {
            ImGui::Image(preview, ImVec2(128.0f, 64.0f));
        }
        ImGui::DragFloat2("UV最小##UvMin", &element.m_uvMin.m_x, 0.01f, 0.0f, 1.0f);
        ImGui::DragFloat2("UV最大##UvMax", &element.m_uvMax.m_x, 0.01f, 0.0f, 1.0f);
        ImGui::DragFloat4("9スライス##NineSlice", &element.m_nineSlice.m_x, 1.0f, 0.0f, 2048.0f);
    }
    else if (element.m_type == UI_ELEMENT_TYPE::PANEL)
    {
        ImGui::DragFloat("角丸##PanelRounding", &element.m_rounding, 1.0f, 0.0f, 256.0f);
        ImGui::DragFloat("境界線##PanelBorder", &element.m_borderThickness, 0.25f, 0.0f, 32.0f);
    }
    else if (element.m_type == UI_ELEMENT_TYPE::TEXT)
    {
        InputString("テキスト##ElementText", element.m_text, 256);
        ImGui::DragFloat("フォント倍率##FontScale", &element.m_fontScale, 0.05f, 0.1f, 10.0f);
        const char* aligns[] = { "左", "中央", "右" };
        int align = static_cast<int>(element.m_textAlign);
        if (ImGui::Combo("配置##TextAlign", &align, aligns, IM_ARRAYSIZE(aligns)))
        {
            element.m_textAlign = static_cast<UI_TEXT_ALIGN>(align);
        }
    }
    else if (element.m_type == UI_ELEMENT_TYPE::BAR)
    {
        const char* directions[] = { "LR", "RL", "BT", "TB" };
        int direction = static_cast<int>(element.m_barDirection);
        if (ImGui::Combo("方向##BarDirection", &direction, directions, IM_ARRAYSIZE(directions)))
        {
            element.m_barDirection = static_cast<UI_BAR_DIRECTION>(direction);
        }
        ImGui::ColorEdit4("背景色##BarBackgroundColor", &element.m_backgroundColor.m_x);
    }
}

/** @brief キーボード移動とスナップを選択要素へ適用します。 */
void UiEditorSystem::ApplyNudge()
{
    if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_layout.m_elements.size())
    {
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    // 入力欄のカーソル操作で、選択要素まで動かさないようにします。
    if (io.WantTextInput)
    {
        return;
    }
    UiElement& element = m_layout.m_elements[static_cast<std::size_t>(m_selectedIndex)];
    float amount = 1.0f;
    if (io.KeyShift)
    {
        amount = 10.0f;
    }
    const bool isLeftPressed = ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
    const bool isRightPressed = ImGui::IsKeyPressed(ImGuiKey_RightArrow);
    const bool isUpPressed = ImGui::IsKeyPressed(ImGuiKey_UpArrow);
    const bool isDownPressed = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
    if (!(isLeftPressed || isRightPressed || isUpPressed || isDownPressed))
    {
        return;
    }

    m_history.Push(m_layout);
    if (isLeftPressed)
    {
        element.m_offset.m_x -= amount;
    }
    if (isRightPressed)
    {
        element.m_offset.m_x += amount;
    }
    if (isUpPressed)
    {
        element.m_offset.m_y -= amount;
    }
    if (isDownPressed)
    {
        element.m_offset.m_y += amount;
    }
    if (m_isSnapEnabled)
    {
        element.m_offset.m_x = std::round(element.m_offset.m_x / m_gridSize) * m_gridSize;
        element.m_offset.m_y = std::round(element.m_offset.m_y / m_gridSize) * m_gridSize;
    }
}

/** @brief 本番ウィンドウ上の選択・ギズモ操作を更新します。 */
void UiEditorSystem::UpdateViewportManipulation()
{
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const bool isPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool isDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool isReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const bool wasDragging = m_gizmo.IsDragging();

    GizmoDrawDesc desc;
    desc.m_space = GIZMO_SPACE::SCREEN_2D;
    const auto updateDesc = [&]()
    {
        if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_layout.m_elements.size())
        {
            return false;
        }
        // 現在のプレビュー状態で非表示の要素はギズモ対象にしない。
        // （画面全体を覆う dead_overlay 等が全クリックを奪い、他要素を選べなくなるのを防ぐ）
        if (!m_runtime.GetHudSystem().IsElementInteractable(m_selectedIndex))
        {
            return false;
        }
        if (!m_runtime.GetHudSystem().GetElementScreenCorners(m_selectedIndex, desc.m_corners))
        {
            return false;
        }
        const UiRect rect = m_runtime.GetHudSystem().GetElementScreenRect(m_selectedIndex);
        const UiElement& element = m_layout.m_elements[static_cast<std::size_t>(m_selectedIndex)];
        desc.m_centerScreen = ImVec2(rect.m_min.x + (rect.m_max.x - rect.m_min.x) * element.m_pivot.m_x, rect.m_min.y + (rect.m_max.y - rect.m_min.y) * element.m_pivot.m_y);
        const float radians = element.m_rotationDegrees * 3.14159265358979323846f / 180.0f;
        desc.m_axisScreen[0] = ImVec2(std::cos(radians), std::sin(radians));
        desc.m_axisScreen[1] = ImVec2(-std::sin(radians), std::cos(radians));
        return true;
    };

    bool hasDesc = updateDesc();
    GizmoHandleHit hovered{};
    if (hasDesc)
    {
        hovered = EditorGizmo::HitTest(desc, mouse);
    }
    if (isPressed && !wasDragging && !io.WantCaptureMouse && hovered.m_handleId < 0)
    {
        m_selectedIndex = m_runtime.GetHudSystem().HitTestTopmost(mouse);
        hasDesc = updateDesc();
    }
    if (!hasDesc)
    {
        return;
    }

    const GizmoHandleHit active = m_gizmo.Update(desc, mouse, isDown, isPressed && !io.WantCaptureMouse, isReleased);
    if (!wasDragging && m_gizmo.IsDragging())
    {
        m_history.Push(m_layout);
    }
    if (active.m_handleId >= 0 && m_gizmo.ConsumedDragThisFrame())
    {
        ApplyGizmoDrag(active.m_handleId, mouse);
    }
    m_gizmo.Draw(desc);
}

/** @brief ギズモのスクリーン差分を選択要素へ反映します。 */
void UiEditorSystem::ApplyGizmoDrag(int _handleId, ImVec2 _mousePosition)
{
    if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_layout.m_elements.size())
    {
        return;
    }
    UiElement& element = m_layout.m_elements[static_cast<std::size_t>(m_selectedIndex)];
    const UiDrawContext& context = m_runtime.GetHudSystem().GetLastDrawContext();
    const ImVec2 screenDelta = m_gizmo.DragDeltaScreen();
    if (_handleId == 9)
    {
        UiElement screenAxisElement = element;
        screenAxisElement.m_rotationDegrees = 0.0f;
        const UiVector2 delta = ScreenDeltaToOffsetDelta(screenAxisElement, screenDelta, m_layout.m_referenceResolution, context.m_screenSize, m_layout.m_scaleMode);
        element.m_offset.m_x += delta.m_x;
        element.m_offset.m_y += delta.m_y;
        if (m_isSnapEnabled)
        {
            element.m_offset.m_x = std::round(element.m_offset.m_x / m_gridSize) * m_gridSize;
            element.m_offset.m_y = std::round(element.m_offset.m_y / m_gridSize) * m_gridSize;
        }
        return;
    }
    if (_handleId == 8)
    {
        const UiRect rect = m_runtime.GetHudSystem().GetElementScreenRect(m_selectedIndex);
        const ImVec2 pivot(rect.m_min.x + (rect.m_max.x - rect.m_min.x) * element.m_pivot.m_x, rect.m_min.y + (rect.m_max.y - rect.m_min.y) * element.m_pivot.m_y);
        const ImVec2 previous(_mousePosition.x - screenDelta.x, _mousePosition.y - screenDelta.y);
        const float previousAngle = std::atan2(previous.y - pivot.y, previous.x - pivot.x);
        const float currentAngle = std::atan2(_mousePosition.y - pivot.y, _mousePosition.x - pivot.x);
        element.m_rotationDegrees += (currentAngle - previousAngle) * 180.0f / 3.14159265358979323846f;
        if (m_runtime.GetWindowSystem().GetKeyboard().IsDown(VK_SHIFT))
        {
            element.m_rotationDegrees = std::round(element.m_rotationDegrees / 15.0f) * 15.0f;
        }
        return;
    }

    UiVector2 localDelta = ScreenDeltaToOffsetDelta(element, screenDelta, m_layout.m_referenceResolution, context.m_screenSize, m_layout.m_scaleMode);
    const bool changesLeft = _handleId == 0 || _handleId == 6 || _handleId == 7;
    const bool changesRight = _handleId == 2 || _handleId == 3 || _handleId == 4;
    const bool changesTop = _handleId == 0 || _handleId == 1 || _handleId == 2;
    const bool changesBottom = _handleId == 4 || _handleId == 5 || _handleId == 6;
    // 掴んだ辺に応じて、マウス移動を幅・高さの増減へ変換します。
    float widthDelta = 0.0f;
    if (changesLeft)
    {
        widthDelta = -localDelta.m_x;
    }
    else if (changesRight)
    {
        widthDelta = localDelta.m_x;
    }
    float heightDelta = 0.0f;
    if (changesTop)
    {
        heightDelta = -localDelta.m_y;
    }
    else if (changesBottom)
    {
        heightDelta = localDelta.m_y;
    }
    const KeyboardInput& keyboard = m_runtime.GetWindowSystem().GetKeyboard();
    if (keyboard.IsDown(VK_SHIFT))
    {
        // Shift中は、大きく動かした方向を基準に縦横比を維持します。
        float ratio = 1.0f;
        if (element.m_size.m_y > 0.0001f)
        {
            ratio = element.m_size.m_x / element.m_size.m_y;
        }
        if (std::abs(widthDelta) >= std::abs(heightDelta * ratio))
        {
            heightDelta = widthDelta / ratio;
        }
        else
        {
            widthDelta = heightDelta * ratio;
        }
    }
    const bool isCenterFixed = keyboard.IsDown(VK_MENU);
    // Alt中はサイズの変化量を倍にし、基準点の位置補正を省きます。
    if (isCenterFixed)
    {
        widthDelta *= 2.0f;
        heightDelta *= 2.0f;
    }
    else
    {
        float localShiftX = 0.0f;
        if (changesLeft)
        {
            localShiftX = -(1.0f - element.m_pivot.m_x) * widthDelta;
        }
        else if (changesRight)
        {
            localShiftX = element.m_pivot.m_x * widthDelta;
        }
        float localShiftY = 0.0f;
        if (changesTop)
        {
            localShiftY = -(1.0f - element.m_pivot.m_y) * heightDelta;
        }
        else if (changesBottom)
        {
            localShiftY = element.m_pivot.m_y * heightDelta;
        }
        const float radians = element.m_rotationDegrees * 3.14159265358979323846f / 180.0f;
        element.m_offset.m_x += localShiftX * std::cos(radians) - localShiftY * std::sin(radians);
        element.m_offset.m_y += localShiftX * std::sin(radians) + localShiftY * std::cos(radians);
    }
    element.m_size.m_x = (std::max)(element.m_size.m_x + widthDelta, 1.0f);
    element.m_size.m_y = (std::max)(element.m_size.m_y + heightDelta, 1.0f);
}

/** @brief Undo/Redoショートカットを処理します。 */
void UiEditorSystem::HandleHistoryShortcuts()
{
    // テキスト編集中は、文字入力側のUndo/Redoに任せます。
    if (ImGui::GetIO().WantTextInput)
    {
        return;
    }
    const KeyboardInput& keyboard = m_runtime.GetWindowSystem().GetKeyboard();
    if (!keyboard.IsDown(VK_CONTROL))
    {
        return;
    }
    bool isChanged = false;
    if (keyboard.IsPressed('Z'))
    {
        isChanged = m_history.Undo(m_layout);
    }
    else if (keyboard.IsPressed('Y'))
    {
        isChanged = m_history.Redo(m_layout);
    }
    if (isChanged && static_cast<std::size_t>((std::max)(m_selectedIndex, 0)) >= m_layout.m_elements.size())
    {
        if (m_layout.m_elements.empty())
        {
            m_selectedIndex = -1;
        }
        else
        {
            m_selectedIndex = static_cast<int>(m_layout.m_elements.size()) - 1;
        }
    }
}

/** @brief 画面中央と三分割ガイドを本番画面へ描画します。 */
void UiEditorSystem::DrawGuides() const
{
    if (!m_areGuidesVisible)
    {
        return;
    }
    const UiDrawContext& context = m_runtime.GetHudSystem().GetLastDrawContext();
    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    if (drawList == nullptr)
    {
        return;
    }
    constexpr ImU32 COLOR = IM_COL32(80, 180, 255, 90);
    for (int part = 1; part <= 2; ++part)
    {
        const float x = context.m_originOffset.x + context.m_screenSize.x * static_cast<float>(part) / 3.0f;
        const float y = context.m_originOffset.y + context.m_screenSize.y * static_cast<float>(part) / 3.0f;
        drawList->AddLine(ImVec2(x, context.m_originOffset.y), ImVec2(x, context.m_originOffset.y + context.m_screenSize.y), COLOR);
        drawList->AddLine(ImVec2(context.m_originOffset.x, y), ImVec2(context.m_originOffset.x + context.m_screenSize.x, y), COLOR);
    }
}
