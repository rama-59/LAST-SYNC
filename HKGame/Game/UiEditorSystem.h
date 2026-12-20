#pragma once

#include <optional>
#include <string>
#include <vector>

#include "HKClientRuntime/Presentation/UI/Hud/HudSystem.h"
#include "HKClientRuntime/Presentation/UI/Layout/UiLayout.h"
#include "EditorGizmo.h"
#include "EditorHistory.h"

class ClientRuntime;

/** @brief HKGame専用のHUDレイアウト編集UIを管理します。 */
class UiEditorSystem final
{
public:
    /** @brief UIエディタを生成します。 */
    UiEditorSystem(ClientRuntime& _runtime, std::string _layoutFilePath);
    /** @brief レイアウトを読み込み、編集状態を準備します。 */
    bool Initialize();
    /** @brief プレビュー差し込みを解除します。 */
    void Shutdown();
    /** @brief UI編集パネルと選択ガイドを描画します。 */
    void RenderGui();

private:
    /** @brief Data/UI内にあるレイアウトファイルを選択候補へ集めます。 */
    void RefreshLayoutFiles();
    /** @brief 保存・読み込み先と未保存状態を表示します。 */
    void RenderLayoutSelector();
    /** @brief 未保存の内容を保存・破棄・保持する選択を表示します。 */
    void RenderLayoutChangeConfirmation();
    /** @brief 切り替え先を検証してから、未保存なら確認待ちにします。 */
    void RequestLayoutChange(const std::string& _path);
    /** @brief 保存に成功した場合、または破棄を選んだ場合だけ切り替えます。 */
    bool ConfirmLayoutChange(bool _saveChanges);
    /** @brief 保存できた場合だけ現在の保存先と比較基準を更新します。 */
    bool SaveLayout(const std::string& _path);
    /** @brief 現在のレイアウトが保存時から変わっているか確認します。 */
    bool HasUnsavedChanges() const;
    /** @brief 別レイアウトへ履歴やドラッグ操作を引き継がないようにします。 */
    void ResetLayoutEditing();
    /** @brief 指定種別の要素を末尾へ追加します。 */
    void AddElement(UI_ELEMENT_TYPE _type);
    /** @brief 選択中の要素を複製します。 */
    void DuplicateSelected();
    /** @brief 選択中の要素を削除します。 */
    void DeleteSelected();
    /** @brief 選択要素を描画順で上下へ移動します。 */
    void MoveSelected(int _direction);
    /** @brief 選択要素の共通・種別固有プロパティを描画します。 */
    void RenderSelectedProperties();
    /** @brief キーボード移動とスナップを選択要素へ適用します。 */
    void ApplyNudge();
    /** @brief 本番ウィンドウ上の選択・ギズモ操作を更新します。 */
    void UpdateViewportManipulation();
    /** @brief ギズモのスクリーン差分を選択要素へ反映します。 */
    void ApplyGizmoDrag(int _handleId, ImVec2 _mousePosition);
    /** @brief Undo/Redoショートカットを処理します。 */
    void HandleHistoryShortcuts();
    /** @brief 画面中央と三分割ガイドを本番画面へ描画します。 */
    void DrawGuides() const;

    ClientRuntime& m_runtime;
    UiLayout m_layout;
    UiLayout m_revertLayout;
    HudMockValues m_mock;
    EditorGizmo m_gizmo;
    EditorHistory<UiLayout> m_history;
    std::string m_layoutFilePath;
    std::vector<std::string> m_layoutFiles;
    std::string m_layoutListError;
    std::string m_saveAsFilePath;
    std::optional<UiLayout> m_pendingLayout;
    std::string m_pendingLayoutPath;
    bool m_hasSavedLayout = false;
    bool m_isInitialized = false;
    std::string m_statusMessage;
    int m_selectedIndex = -1;
    int m_addTypeIndex = 0;
    int m_previewStateIndex = 1;
    bool m_isSnapEnabled = false;
    bool m_areGuidesVisible = true;
    bool m_isPropertyEditing = false;
    float m_gridSize = 8.0f;
};

