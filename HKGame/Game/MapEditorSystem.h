#pragma once

#include "01-Core/ObjectId.h"
#include "HKGameShared/World/Map/MapData.h"
#include "EditorGizmo.h"
#include "EditorGizmoMath.h"
#include "EditorHistory.h"

#include <string>
#include <optional>
#include <vector>

class GameObject;
class GameWorld;
class ClientRuntime;

/**
 * @brief HKGame専用のマップ編集と保存UIを管理します。
 */
class MapEditorSystem final
{
public:
    /**
     * @brief マップエディタを生成します。
     * @param[in,out] world 編集結果を表示するGameWorldです。
     * @param[in] _mapFilePath 初期マップファイルのパスです。
     */
    MapEditorSystem(ClientRuntime& _runtime, std::string _mapFilePath);

    /**
     * @brief マップファイルを読み込み、編集用オブジェクトを生成します。
     * @return 既存ファイルを読み込めた場合はtrueを返します。未作成時は空マップで開始します。
     */
    bool Initialize();

    /**
     * @brief ImGuiのマップ編集UIを描画します。
     */
    void RenderGui();

    /** @brief 編集用ワールドオブジェクトの表示を切り替えます。 */
    void SetVisible(bool _isVisible);

    /** @brief 編集中のマップデータを取得します。 @return 未保存の編集内容を含む現在のMapDataを返します。 */
    const MapData& GetMapData() const;

public:
    bool HasUnsavedChanges() const;
    bool RequestMapChange(const std::string& _path);
    bool ConfirmMapChange(bool _saveChanges);
    void CancelMapChange();
    void AdvanceMapChange();
    bool IsMapLoading() const { return m_pendingMap.has_value(); }
    bool NeedsMapConfirmation() const { return !m_confirmMapPath.empty(); }
    const std::string& GetMapPath() const { return m_loadedMapPath; }
    const std::string& GetStatus() const { return m_statusMessage; }
private:
    bool BeginMapChange(const std::string& _path);
    void RenderMapSelector();
    /**
     * @brief 指定種別のマップ要素を追加します。
     * @param[in] _type 追加する要素種別です。
     */
    void AddObject(MAP_OBJECT_TYPE _type);

    /**
     * @brief 選択中のマップ要素を削除します。
     */
    void RemoveSelectedObject();

    /**
     * @brief 現在のMapDataから編集用GameObjectを作り直します。
     */
    void RebuildWorldObjects();

    /**
     * @brief 1つの保存データから編集用GameObjectを生成します。
     * @param[in] _objectData 生成元の保存データです。
     * @return 生成したGameObjectのIDです。
     */
    ObjectId CreateWorldObject(const MapObjectData& _objectData, bool _strict = false, bool _hidden = false);

    /**
     * @brief 保存データのTransformと色を表示中のGameObjectへ反映します。
     * @param[in] _index 反映する要素の添字です。
     */
    void ApplyObjectData(std::size_t _index);

    /**
     * @brief 選択中の要素だけ縁取り表示を有効にします。
     */
    void UpdateSelectionAppearance();

    /**
     * @brief マップファイルを保存します。
     */
    bool SaveMap();

    /**
     * @brief マップファイルを再読み込みします。
     */
    void ReloadMap();
    /** @brief 本番ウィンドウ上のピッキングと3Dギズモを更新します。 */
    void UpdateViewportManipulation();
    /** @brief 現在の選択とカメラから3Dギズモ描画値を生成します。 */
    bool BuildGizmoDesc(GizmoDrawDesc& _desc) const;
    /** @brief 選択物体と座標系からワールドのギズモ基底を生成します。 @param[out] _frame 描画・ドラッグ共通の基底です。 @return 選択が有効な場合はtrueです。 */
    bool BuildGizmoFrame(WorldGizmoFrame& _frame) const;
    /** @brief 開始姿勢とドラッグ用の固定基準を保存します。 @param[in] _handleId 掴んだハンドルです。 @param[in] _desc 描画値です。 @return 基準を取得できた場合はtrueです。 */
    bool BeginGizmoDrag(int _handleId, const GizmoDrawDesc& _desc);
    /** @brief 選択や表示の切り替え前にドラッグ基準とカメラ抑制を解除します。 */
    void CancelGizmoDrag();
    /** @brief 開始状態からの累積ドラッグ量を選択オブジェクトへ反映します。 @param[in] _handleId 掴んだハンドルです。 */
    void ApplyGizmoDrag(int _handleId);
    /** @brief Undo/Redoショートカットを処理します。 */
    void HandleHistoryShortcuts();
    /** @brief 指定スクリーン点で最前面のマップ要素を選択します。 */
    void PickObject(ImVec2 _screenPoint);

private:
    ClientRuntime& m_runtime;
    GameWorld& m_world;
    MapData m_mapData;
    MapData m_savedMapData;
    std::string m_loadedMapPath, m_savedMapPath, m_confirmMapPath, m_pendingMapPath;
    std::optional<MapData> m_pendingMap;
    std::vector<ObjectId> m_stagedMapIds;
    std::size_t m_mapLoadIndex = 0;
    std::vector<ObjectId> m_objectIds;
    std::string m_mapFilePath;
    std::string m_statusMessage;
    int m_selectedIndex = -1;
    int m_addObjectTypeIndex = 0;
    bool m_isVisible = true;
    bool m_isPropertyEditing = false;
    bool m_isLightingEditing = false;
    GIZMO_MODE m_gizmoMode = GIZMO_MODE::TRANSLATE;
    GIZMO_SPACE_MODE m_gizmoSpace = GIZMO_SPACE_MODE::WORLD;
    MapObjectData m_dragStartObject;
    int m_dragObjectIndex = -1;
    WorldGizmoDragState m_dragState;
    DirectX::XMFLOAT4X4 m_dragView{};
    DirectX::XMFLOAT4X4 m_dragProjection{};
    ImVec2 m_dragScreenSize{};
    ImVec2 m_dragViewportOffset{};
    EditorGizmo m_gizmo;
    EditorHistory<MapData> m_history;
};


