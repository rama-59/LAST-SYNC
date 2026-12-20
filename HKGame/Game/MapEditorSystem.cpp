#include "MapEditorSystem.h"

#include "EditorPick.h"
#include "HKGameShared/World/Map/MapCatalog.h"
#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "HKGameShared/World/Map/MapDataSerializer.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ModelCache.h"
#include "11-Component/02-Renderer/BoxRendererComponent.h"
#include "11-Component/02-Renderer/ConeRendererComponent.h"
#include "11-Component/02-Renderer/CylinderRendererComponent.h"
#include "11-Component/02-Renderer/RendererComponent.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"
#include "11-Component/02-Renderer/SphereRendererComponent.h"
#include "13-Render/RenderSystem.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace
{
    constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
    constexpr float GIZMO_ROTATION_RADIUS_PIXELS = 64.0f;
    constexpr float PLAYER_SPAWN_HORIZONTAL_SCALE = 0.5f;
    constexpr Vector3 PLAYER_SPAWN_COLOR{ 1.0f, 0.0f, 1.0f };
    constexpr std::array<MAP_OBJECT_TYPE, 6> ADDABLE_TYPES{
        MAP_OBJECT_TYPE::BOX,
        MAP_OBJECT_TYPE::SPHERE,
        MAP_OBJECT_TYPE::CYLINDER,
        MAP_OBJECT_TYPE::CONE,
        MAP_OBJECT_TYPE::PLAYER_SPAWN,
        MAP_OBJECT_TYPE::MODEL
    };

    /** @brief マップ要素種別の保存値をエディター表示用文字列へ変換します。 @param[in] _type 表示対象のマップ要素種別です。 @return 日本語表示名です。 */
    const char* GetMapObjectTypeLabel(MAP_OBJECT_TYPE _type)
    {
        switch (_type)
        {
        case MAP_OBJECT_TYPE::BOX: return "箱";
        case MAP_OBJECT_TYPE::SPHERE: return "球";
        case MAP_OBJECT_TYPE::CYLINDER: return "円柱";
        case MAP_OBJECT_TYPE::CONE: return "円錐";
        case MAP_OBJECT_TYPE::PLAYER_SPAWN: return "プレイヤースポーン";
        case MAP_OBJECT_TYPE::MODEL: return "モデル";
        default: return "不明";
        }
    }

    /**
     * @brief 編集用オイラー角からエンジンのQuaternionを作成します。
     * @param[in] _rotationDegrees XYZ回転角です。
     * @return 作成したQuaternionです。
     */
    Quaternion MakeQuaternion(const Vector3& _rotationDegrees)
    {
        return Quaternion::CreateFromYawPitchRoll(
            _rotationDegrees.y * DEGREES_TO_RADIANS,
            _rotationDegrees.x * DEGREES_TO_RADIANS,
            _rotationDegrees.z * DEGREES_TO_RADIANS);
    }

    /**
     * @brief 保存スケールからHKGame上の表示スケールを作成します。
     * @param[in] _objectData 表示対象のマップ要素です。
     * @return スポーンポイントだけ幅と奥行きを半分にした表示スケールです。
     */
    Vector3 GetDisplayScale(const MapObjectData& _objectData)
    {
        Vector3 displayScale = _objectData.m_scale;
        if (_objectData.m_type == MAP_OBJECT_TYPE::PLAYER_SPAWN)
        {
            displayScale.x *= PLAYER_SPAWN_HORIZONTAL_SCALE;
            displayScale.z *= PLAYER_SPAWN_HORIZONTAL_SCALE;
        }
        return displayScale;
    }

    /**
     * @brief マップ要素のHKGame上の表示色を取得します。
     * @param[in] _objectData 表示対象のマップ要素です。
     * @return スポーンポイントはマゼンタ、それ以外は保存色を返します。
     */
    Vector3 GetDisplayColor(const MapObjectData& _objectData)
    {
        if (_objectData.m_type == MAP_OBJECT_TYPE::PLAYER_SPAWN)
        {
            return PLAYER_SPAWN_COLOR;
        }
        return _objectData.m_color;
    }
}

MapEditorSystem::MapEditorSystem(ClientRuntime& _runtime, std::string _mapFilePath)
    : m_runtime(_runtime)
    , m_world(_runtime.GetWorld())
    , m_mapFilePath(std::move(_mapFilePath))
{}

bool MapEditorSystem::Initialize()
{
    const bool isLoaded = MapDataSerializer::Load(m_mapFilePath, m_mapData);
    if (isLoaded)
    {
        m_statusMessage = "マップを読み込みました。";
    }
    else
    {
        m_statusMessage = "新規マップです。保存するとファイルを作成します。";
    }
    m_runtime.GetRenderSystem().SetSceneLighting(m_mapData.m_lighting);
    m_history.Clear();
    RebuildWorldObjects();
    m_savedMapData = m_mapData;
    m_savedMapPath = m_mapFilePath;
    m_loadedMapPath = m_mapFilePath;
    return isLoaded;
}

void MapEditorSystem::RenderGui()
{
    AdvanceMapChange();
    if (!IsMapLoading() && !NeedsMapConfirmation())
    {
        HandleHistoryShortcuts();
        UpdateViewportManipulation();
    }
    ImGui::Begin("マップエディタ##MapEditor");

    RenderMapSelector();
    ImGui::BeginDisabled(IsMapLoading() || NeedsMapConfirmation());

    const char* modeText = "拡縮 (3)";
    if (m_gizmoMode == GIZMO_MODE::TRANSLATE)
    {
        modeText = "移動 (1)";
    }
    else if (m_gizmoMode == GIZMO_MODE::ROTATE)
    {
        modeText = "回転 (2)";
    }
    // 拡縮は、座標系の選択にかかわらず物体自身の軸で操作します。
    const char* spaceText = "Local";
    if (m_gizmoMode != GIZMO_MODE::SCALE && m_gizmoSpace == GIZMO_SPACE_MODE::WORLD)
    {
        spaceText = "World";
    }
    ImGui::Text("ギズモ: %s / %s (X) / Shift: スナップ", modeText, spaceText);
    ImGui::BeginDisabled(m_gizmo.IsDragging());
    if (ImGui::RadioButton("World##MapGizmoSpace", m_gizmoSpace == GIZMO_SPACE_MODE::WORLD))
    {
        m_gizmoSpace = GIZMO_SPACE_MODE::WORLD;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Local##MapGizmoSpace", m_gizmoSpace == GIZMO_SPACE_MODE::LOCAL))
    {
        m_gizmoSpace = GIZMO_SPACE_MODE::LOCAL;
    }
    ImGui::EndDisabled();
    ImGui::TextUnformatted("カメラ: 右ドラッグ=回転 / Q,E=ズーム / WASD=移動 / Space,Shift=上下");

    std::array<char, 260> filePath{};
    strncpy_s(filePath.data(), filePath.size(), m_mapFilePath.c_str(), _TRUNCATE);
    if (ImGui::InputText("マップファイル##MapFile", filePath.data(), filePath.size()))
    {
        m_mapFilePath = filePath.data();
    }

    std::array<char, 128> mapName{};
    strncpy_s(mapName.data(), mapName.size(), m_mapData.m_name.c_str(), _TRUNCATE);
    if (ImGui::InputText("マップ名##MapName", mapName.data(), mapName.size()))
    {
        m_mapData.m_name = mapName.data();
    }

    ImGui::Separator();
    ImGui::TextUnformatted("シーンライティング");
    const MapData beforeLighting = m_mapData;
    // 変更済みでも後続の入力欄を描画するため、各呼び出しの結果を |= で集めます。
    bool isLightingChanged = false;
    isLightingChanged |= ImGui::DragFloat3(
        "方向##SceneLightingDirection",
        &m_mapData.m_lighting.m_direction.x,
        0.05f,
        -10.0f,
        10.0f);
    isLightingChanged |= ImGui::ColorEdit3(
        "平行光の色##SceneLightingColor",
        &m_mapData.m_lighting.m_color.x);
    isLightingChanged |= ImGui::DragFloat(
        "平行光の強さ##SceneLightingIntensity",
        &m_mapData.m_lighting.m_intensity,
        0.05f,
        0.0f,
        10.0f);
    isLightingChanged |= ImGui::ColorEdit3(
        "環境光の色##SceneLightingAmbientColor",
        &m_mapData.m_lighting.m_ambientColor.x);
    isLightingChanged |= ImGui::DragFloat(
        "環境光の強さ##SceneLightingAmbientIntensity",
        &m_mapData.m_lighting.m_ambientIntensity,
        0.05f,
        0.0f,
        2.0f);
    isLightingChanged |= ImGui::DragFloat(
        "スペキュラの鋭さ##SceneLightingSpecularPower",
        &m_mapData.m_lighting.m_specularPower,
        1.0f,
        1.0f,
        256.0f);
    isLightingChanged |= ImGui::DragFloat(
        "スペキュラの強さ##SceneLightingSpecularIntensity",
        &m_mapData.m_lighting.m_specularIntensity,
        0.05f,
        0.0f,
        4.0f);
    isLightingChanged |= ImGui::Checkbox(
        "シャドウを有効化##SceneLightingShadow",
        &m_mapData.m_lighting.m_isShadowEnabled);
    if (isLightingChanged)
    {
        if (!m_isLightingEditing)
        {
            m_history.Push(beforeLighting);
        }
        m_runtime.GetRenderSystem().SetSceneLighting(m_mapData.m_lighting);
    }
    m_isLightingEditing = ImGui::IsAnyItemActive();

    if (ImGui::Button("マップを保存##SaveMap"))
    {
        SaveMap();
    }
    ImGui::SameLine();
    if (ImGui::Button("マップを再読み込み##ReloadMap"))
    {
        ReloadMap();
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(m_statusMessage.c_str());

    ImGui::Separator();
    const char* typeNames[] = { "箱", "球", "円柱", "円錐", "プレイヤースポーン", "モデル" };
    ImGui::Combo("追加種別##AddObjectType", &m_addObjectTypeIndex, typeNames, IM_ARRAYSIZE(typeNames));
    if (ImGui::Button("オブジェクトを追加##AddObject"))
    {
        AddObject(ADDABLE_TYPES[static_cast<std::size_t>(m_addObjectTypeIndex)]);
    }
    ImGui::SameLine();
    if (ImGui::Button("選択項目を削除##DeleteObject"))
    {
        RemoveSelectedObject();
    }

    ImGui::Separator();
    ImGui::BeginChild("MapObjectList", ImVec2(240.0f, 0.0f), true);
    for (std::size_t index = 0; index < m_mapData.m_objects.size(); ++index)
    {
        const MapObjectData& objectData = m_mapData.m_objects[index];
        const std::string label = objectData.m_name + " [" + GetMapObjectTypeLabel(objectData.m_type) + "]##"
            + std::to_string(index);
        if (ImGui::Selectable(label.c_str(), m_selectedIndex == static_cast<int>(index)))
        {
            m_selectedIndex = static_cast<int>(index);
            UpdateSelectionAppearance();
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginGroup();
    if (m_selectedIndex >= 0
        && static_cast<std::size_t>(m_selectedIndex) < m_mapData.m_objects.size())
    {
        const std::size_t selectedIndex = static_cast<std::size_t>(m_selectedIndex);
        MapObjectData& objectData = m_mapData.m_objects[selectedIndex];
        const MapData beforeProperties = m_mapData;

        std::array<char, 128> objectName{};
        strncpy_s(objectName.data(), objectName.size(), objectData.m_name.c_str(), _TRUNCATE);
        bool isChanged = false;
        if (ImGui::InputText("名前##MapObjectName", objectName.data(), objectName.size()))
        {
            objectData.m_name = objectName.data();
            isChanged = true;
        }
        isChanged |= ImGui::DragFloat3("位置##MapObjectPosition", &objectData.m_position.x, 0.1f);
        isChanged |= ImGui::DragFloat3("回転##MapObjectRotation", &objectData.m_rotationDegrees.x, 1.0f);
        isChanged |= ImGui::DragFloat3("スケール##MapObjectScale", &objectData.m_scale.x, 0.05f, 0.01f, 1000.0f);
        if (objectData.m_type != MAP_OBJECT_TYPE::PLAYER_SPAWN)
        {
            isChanged |= ImGui::ColorEdit3("色##MapObjectColor", &objectData.m_color.x);
            isChanged |= ImGui::Checkbox("地面として扱う##IsGround", &objectData.m_isGround);
            isChanged |= ImGui::Checkbox("衝突を有効にする##HasCollision", &objectData.m_hasCollision);
            if (objectData.m_hasCollision)
            {
                isChanged |= ImGui::DragFloat3("衝突中心##CollisionCenter", &objectData.m_collisionCenter.x, 0.01f);
                isChanged |= ImGui::DragFloat3("衝突半径##CollisionExtents", &objectData.m_collisionHalfExtents.x, 0.01f, 0.001f, 1000.0f);
            }
        }

        bool isModelReloadRequested = false;
        if (objectData.m_type == MAP_OBJECT_TYPE::MODEL)
        {
            std::array<char, 512> modelPath{};
            strncpy_s(modelPath.data(), modelPath.size(), objectData.m_modelPath.c_str(), _TRUNCATE);
            if (ImGui::InputText("モデルパス##MapModelPath", modelPath.data(), modelPath.size()))
            {
                objectData.m_modelPath = modelPath.data();
            }
            isModelReloadRequested = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SameLine();
            isModelReloadRequested |= ImGui::Button("モデルを再読み込み##ReloadModel");
        }

        if (isChanged)
        {
            objectData.m_scale.x = (std::max)(objectData.m_scale.x, 0.01f);
            objectData.m_scale.y = (std::max)(objectData.m_scale.y, 0.01f);
            objectData.m_scale.z = (std::max)(objectData.m_scale.z, 0.01f);
            ApplyObjectData(selectedIndex);
        }
        if (isModelReloadRequested)
        {
            ApplyObjectData(selectedIndex);
        }
        const bool isPropertyEditing = ImGui::IsAnyItemActive();
        if (isPropertyEditing && !m_isPropertyEditing)
        {
            m_history.Push(beforeProperties);
        }
        m_isPropertyEditing = isPropertyEditing;
    }
    else
    {
        ImGui::TextUnformatted("編集するオブジェクトを選択してください。");
    }
    ImGui::EndGroup();
    ImGui::EndDisabled();
    ImGui::End();
}

/** @brief 編集用ワールドオブジェクトの表示を切り替えます。 */
void MapEditorSystem::SetVisible(bool _isVisible)
{
    if (!_isVisible)
    {
        CancelMapChange();
    }
    // MapからPlayへの切り替えも表示状態が同じまま呼ばれるため、操作状態を先に解除します。
    CancelGizmoDrag();
    if (m_isVisible == _isVisible)
    {
        return;
    }
    m_isVisible = _isVisible;
    m_history.Clear();
    if (_isVisible)
    {
        RebuildWorldObjects();
        return;
    }
    for (ObjectId objectId : m_objectIds)
    {
        if (IsValidObjectId(objectId))
        {
            m_world.DestroyObject(objectId);
        }
    }
    m_objectIds.clear();
}

/** @brief 編集中のマップデータを取得します。 @return 未保存の編集内容を含む現在のMapDataを返します。 */
const MapData& MapEditorSystem::GetMapData() const
{
    return m_mapData;
}

void MapEditorSystem::AddObject(MAP_OBJECT_TYPE _type)
{
    CancelGizmoDrag();
    m_history.Push(m_mapData);
    MapObjectData objectData;
    objectData.m_type = _type;
    objectData.m_name = std::string(ToString(_type)) + std::to_string(m_mapData.m_objects.size() + 1);
    if (_type == MAP_OBJECT_TYPE::PLAYER_SPAWN)
    {
        objectData.m_scale = Vector3{ 0.5f, 0.5f, 0.5f };
        objectData.m_color = PLAYER_SPAWN_COLOR;
    }

    m_mapData.m_objects.push_back(objectData);
    m_objectIds.push_back(CreateWorldObject(m_mapData.m_objects.back()));
    m_selectedIndex = static_cast<int>(m_mapData.m_objects.size() - 1);
    UpdateSelectionAppearance();
}

void MapEditorSystem::RemoveSelectedObject()
{
    CancelGizmoDrag();
    if (m_selectedIndex < 0
        || static_cast<std::size_t>(m_selectedIndex) >= m_mapData.m_objects.size())
    {
        return;
    }

    m_history.Push(m_mapData);
    const std::size_t selectedIndex = static_cast<std::size_t>(m_selectedIndex);
    if (IsValidObjectId(m_objectIds[selectedIndex]))
    {
        m_world.DestroyObject(m_objectIds[selectedIndex]);
    }
    m_mapData.m_objects.erase(m_mapData.m_objects.begin() + selectedIndex);
    m_objectIds.erase(m_objectIds.begin() + selectedIndex);
    if (m_mapData.m_objects.empty())
    {
        m_selectedIndex = -1;
    }
    else
    {
        m_selectedIndex = static_cast<int>((std::min)(selectedIndex, m_mapData.m_objects.size() - 1));
    }
    UpdateSelectionAppearance();
}

void MapEditorSystem::RebuildWorldObjects()
{
    CancelGizmoDrag();
    for (ObjectId objectId : m_objectIds)
    {
        if (IsValidObjectId(objectId))
        {
            m_world.DestroyObject(objectId);
        }
    }
    m_objectIds.clear();
    for (const MapObjectData& objectData : m_mapData.m_objects)
    {
        m_objectIds.push_back(CreateWorldObject(objectData));
    }
    if (m_mapData.m_objects.empty())
    {
        m_selectedIndex = -1;
    }
    else
    {
        m_selectedIndex = 0;
    }
    UpdateSelectionAppearance();
}

ObjectId MapEditorSystem::CreateWorldObject(const MapObjectData& _objectData, bool _strict, bool _hidden)
{
    GameObject* object = m_world.CreateObject();
    if (object == nullptr)
    {
        return INVALID_OBJECT_ID;
    }

    object->SetName(_objectData.m_name);
    RendererComponent* renderer = nullptr;
    switch (_objectData.m_type)
    {
    case MAP_OBJECT_TYPE::BOX:
        renderer = object->AddComponent<BoxRendererComponent>();
        break;
    case MAP_OBJECT_TYPE::SPHERE:
        renderer = object->AddComponent<SphereRendererComponent>();
        break;
    case MAP_OBJECT_TYPE::CYLINDER:
        renderer = object->AddComponent<CylinderRendererComponent>();
        break;
    case MAP_OBJECT_TYPE::CONE:
        renderer = object->AddComponent<ConeRendererComponent>();
        break;
    case MAP_OBJECT_TYPE::PLAYER_SPAWN:
        renderer = object->AddComponent<BoxRendererComponent>();
        break;
    case MAP_OBJECT_TYPE::MODEL:
    {
        const ModelCache::LoadParams params{};
        std::shared_ptr<Model> model;
        if (!_objectData.m_modelPath.empty())
        {
            model = ModelCache::GetOrLoad(
                DataPathResolver::Resolve(_objectData.m_modelPath), params);
        }
        if (model)
        {
            ModelRendererComponent* modelRenderer =
                object->AddComponent<ModelRendererComponent>();
            bool isModelLoaded = false;
            if (modelRenderer != nullptr)
            {
                isModelLoaded = modelRenderer->Load(_objectData.m_modelPath, 1.0f, true, false, true,
                    PlayerAnimationResolver::PLAYER_CLIP_NAMES);
            }
            if (isModelLoaded)
            {
                renderer = modelRenderer;
            }
        }
        if (renderer == nullptr)
        {
            // 切り替え用の仮ロードでは、代替の箱を作らず失敗を呼び出し元へ返します。
            if (_strict)
            {
                m_world.DestroyObject(object->GetId());
                m_world.DestroyObjectProcess();
                return INVALID_OBJECT_ID;
            }
            renderer = object->AddComponent<BoxRendererComponent>();
            m_statusMessage = "モデルの読み込みに失敗しました: " + _objectData.m_modelPath;
        }
        break;
    }
    }

    if (renderer != nullptr)
    {
        const Vector3 displayColor = GetDisplayColor(_objectData);
        renderer->SetColor(displayColor.x, displayColor.y, displayColor.z);
        renderer->SetEnabled(!_hidden);
    }
    object->SetUpdateEnabled(false);
    object->SetFixedUpdateEnabled(false);
    const ObjectId objectId = object->GetId();
    object->GetTransform().m_position = _objectData.m_position;
    object->GetTransform().m_rotation = MakeQuaternion(_objectData.m_rotationDegrees);
    object->GetTransform().m_scale = GetDisplayScale(_objectData);
    return objectId;
}

void MapEditorSystem::ApplyObjectData(std::size_t _index)
{
    if (_index >= m_mapData.m_objects.size() || _index >= m_objectIds.size())
    {
        return;
    }
    GameObject* object = m_world.FindObject(m_objectIds[_index]);
    if (object == nullptr)
    {
        return;
    }

    const MapObjectData& objectData = m_mapData.m_objects[_index];
    if (objectData.m_type == MAP_OBJECT_TYPE::MODEL)
    {
        const ModelRendererComponent* modelRenderer =
            object->GetComponent<ModelRendererComponent>();
        if (modelRenderer == nullptr
            || modelRenderer->GetSourcePath() != objectData.m_modelPath)
        {
            m_world.DestroyObject(m_objectIds[_index]);
            m_objectIds[_index] = CreateWorldObject(objectData);
            UpdateSelectionAppearance();
            return;
        }
    }
    object->SetName(objectData.m_name);
    object->GetTransform().m_position = objectData.m_position;
    object->GetTransform().m_rotation = MakeQuaternion(objectData.m_rotationDegrees);
    object->GetTransform().m_scale = GetDisplayScale(objectData);
    if (RendererComponent* renderer = object->GetComponent<RendererComponent>())
    {
        const Vector3 displayColor = GetDisplayColor(objectData);
        renderer->SetColor(displayColor.x, displayColor.y, displayColor.z);
    }
}

// 選択中の要素だけ縁取り表示を有効にする関数
void MapEditorSystem::UpdateSelectionAppearance()
{
    for (std::size_t index = 0; index < m_objectIds.size(); ++index)
    {
        GameObject* object = m_world.FindObject(m_objectIds[index]);
        if (object == nullptr)
        {
            continue;
        }

        RendererComponent* renderer = object->GetComponent<RendererComponent>();
        if (renderer != nullptr)
        {
            renderer->SetSelected(static_cast<int>(index) == m_selectedIndex);
        }
    }
}

bool MapEditorSystem::SaveMap()
{
    const bool isSaved = MapDataSerializer::Save(m_mapFilePath, m_mapData);
    if (isSaved)
    {
        m_statusMessage = "マップを保存しました。";
    }
    else
    {
        m_statusMessage = "マップの保存に失敗しました。";
    }
    if (isSaved)
    {
        m_savedMapData = m_mapData;
        m_savedMapPath = m_mapFilePath;
        m_loadedMapPath = m_mapFilePath;
    }
    return isSaved;
}

void MapEditorSystem::ReloadMap()
{
    MapData loadedMap;
    if (!MapDataSerializer::Load(m_mapFilePath, loadedMap))
    {
        m_statusMessage = "マップの再読み込みに失敗しました。";
        return;
    }
    m_mapData = std::move(loadedMap);
    m_runtime.GetRenderSystem().SetSceneLighting(m_mapData.m_lighting);
    m_history.Clear();
    RebuildWorldObjects();
    m_statusMessage = "マップを再読み込みしました。";
    m_savedMapData = m_mapData;
    m_savedMapPath = m_mapFilePath;
    m_loadedMapPath = m_mapFilePath;
}

/** @brief 本番ウィンドウ上のピッキングと3Dギズモを更新します。 */
void MapEditorSystem::UpdateViewportManipulation()
{
    if (!m_isVisible)
    {
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (m_gizmo.IsDragging() && m_dragObjectIndex != m_selectedIndex)
    {
        CancelGizmoDrag();
    }
    if (!io.WantTextInput && !m_gizmo.IsDragging())
    {
        if (ImGui::IsKeyPressed(ImGuiKey_1))
        {
            m_gizmoMode = GIZMO_MODE::TRANSLATE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_2))
        {
            m_gizmoMode = GIZMO_MODE::ROTATE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_3))
        {
            m_gizmoMode = GIZMO_MODE::SCALE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_X))
        {
            if (m_gizmoSpace == GIZMO_SPACE_MODE::WORLD)
            {
                m_gizmoSpace = GIZMO_SPACE_MODE::LOCAL;
            }
            else
            {
                m_gizmoSpace = GIZMO_SPACE_MODE::WORLD;
            }
        }
    }

    const ImVec2 mouse = io.MousePos;
    const bool isPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool isDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool isReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const bool wasDragging = m_gizmo.IsDragging();
    GizmoDrawDesc desc;
    bool hasDesc = BuildGizmoDesc(desc);
    GizmoHandleHit hovered{};
    if (hasDesc)
    {
        hovered = EditorGizmo::HitTest(desc, mouse);
    }
    if (isPressed && !wasDragging && !io.WantCaptureMouse && hovered.m_handleId < 0)
    {
        PickObject(mouse);
        hasDesc = BuildGizmoDesc(desc);
    }
    if (!hasDesc)
    {
        CancelGizmoDrag();
        return;
    }

    const GizmoHandleHit active = m_gizmo.Update(
        desc, mouse, isDown, isPressed && !io.WantCaptureMouse, isReleased);
    if (!wasDragging && m_gizmo.IsDragging())
    {
        // 開始状態を確保できた操作だけ、取り消し履歴へ登録します。
        if (BeginGizmoDrag(active.m_handleId, desc))
        {
            m_history.Push(m_mapData);
        }
        else
        {
            CancelGizmoDrag();
        }
    }
    if (active.m_handleId >= 0 && m_gizmo.ConsumedDragThisFrame() && m_dragState.m_isValid)
    {
        ApplyGizmoDrag(active.m_handleId);
        BuildGizmoDesc(desc);
    }
    if (!io.WantCaptureMouse)
    {
        desc.m_hoveredHandle = EditorGizmo::HitTest(desc, mouse).m_handleId;
    }
    else
    {
        desc.m_hoveredHandle = -1;
    }
    m_gizmo.Draw(desc);
    m_runtime.SetEditorCameraKeyboardSuppressed(m_gizmo.IsDragging());
}

/** @brief 選択物体と座標系からワールドのギズモ基底を生成します。 @param[out] _frame 共通基底です。 @return 選択が有効な場合はtrueです。 */
bool MapEditorSystem::BuildGizmoFrame(WorldGizmoFrame& _frame) const
{
    if (m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_mapData.m_objects.size())
    {
        return false;
    }
    const MapObjectData& objectData = m_mapData.m_objects[static_cast<std::size_t>(m_selectedIndex)];
    _frame = {};
    _frame.m_center = objectData.m_position;
    _frame.m_mode = m_gizmoMode;
    _frame.m_rotationRadiusPixels = GIZMO_ROTATION_RADIUS_PIXELS;
    if (m_gizmoSpace == GIZMO_SPACE_MODE::LOCAL || m_gizmoMode == GIZMO_MODE::SCALE)
    {
        _frame.m_basis = MakeLocalAxisBasis(DirectX::XMMatrixRotationQuaternion(MakeQuaternion(objectData.m_rotationDegrees)));
    }
    return true;
}

/** @brief 現在の選択とカメラから3Dギズモ描画値を生成します。 @param[out] _desc 描画値です。 @return 投影できた場合はtrueです。 */
bool MapEditorSystem::BuildGizmoDesc(GizmoDrawDesc& _desc) const
{
    WorldGizmoFrame frame;
    if (!BuildGizmoFrame(frame))
    {
        return false;
    }
    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    const ImVec2 screenSize(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    return BuildWorldGizmoDesc(frame, camera.GetView(false), camera.GetProj(false),
        screenSize, ImGui::GetMainViewport()->Pos, _desc);
}

/** @brief 開始姿勢とドラッグ用の固定基準を保存します。 @param[in] _handleId 掴んだハンドルです。 @param[in] _desc 描画値です。 @return 基準を取得できた場合はtrueです。 */
bool MapEditorSystem::BeginGizmoDrag(int _handleId, const GizmoDrawDesc& _desc)
{
    WorldGizmoFrame frame;
    if (!BuildGizmoFrame(frame))
    {
        return false;
    }
    m_dragObjectIndex = m_selectedIndex;
    m_dragStartObject = m_mapData.m_objects[static_cast<std::size_t>(m_selectedIndex)];
    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    m_dragView = camera.GetView(false);
    m_dragProjection = camera.GetProj(false);
    m_dragScreenSize = ImVec2(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    m_dragViewportOffset = ImGui::GetMainViewport()->Pos;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const EditorRay ray = ScreenPointToRay(m_dragView, m_dragProjection,
        ImVec2(mouse.x - m_dragViewportOffset.x, mouse.y - m_dragViewportOffset.y), m_dragScreenSize);
    const auto inverseView = DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&m_dragView));
    const Vector3 viewDirection(inverseView.r[2]);
    return BeginWorldGizmoDrag(frame, _desc, m_dragView, m_dragProjection,
        m_dragScreenSize, m_dragViewportOffset, mouse, ray, viewDirection, _handleId, m_dragState);
}

/** @brief 選択や表示の切り替え前にドラッグ基準とカメラ抑制を解除します。 */
void MapEditorSystem::CancelGizmoDrag()
{
    m_gizmo.CancelDrag();
    m_dragState = {};
    m_dragObjectIndex = -1;
    m_runtime.SetEditorCameraKeyboardSuppressed(false);
}

/** @brief 開始状態からの累積ドラッグ量を選択オブジェクトへ反映します。 @param[in] _handleId 掴んだハンドルです。 */
void MapEditorSystem::ApplyGizmoDrag(int _handleId)
{
    // 選択が変わった後に、前の物体のドラッグ基準を適用しないようにします。
    if (!m_dragState.m_isValid || m_selectedIndex != m_dragObjectIndex
        || m_selectedIndex < 0 || static_cast<std::size_t>(m_selectedIndex) >= m_mapData.m_objects.size())
    {
        return;
    }
    MapObjectData& objectData = m_mapData.m_objects[static_cast<std::size_t>(m_selectedIndex)];
    const bool isSnap = m_runtime.GetWindowSystem().GetKeyboard().IsDown(VK_SHIFT);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const EditorRay ray = ScreenPointToRay(m_dragView, m_dragProjection,
        ImVec2(mouse.x - m_dragViewportOffset.x, mouse.y - m_dragViewportOffset.y), m_dragScreenSize);
    int axisIndex = -1;
    if (_handleId >= 10 && _handleId <= 12)
    {
        axisIndex = _handleId - 10;
    }
    const GIZMO_MODE mode = m_dragState.m_frame.m_mode;
    if (mode == GIZMO_MODE::TRANSLATE)
    {
        float snapInterval = 0.0f;
        if (isSnap)
        {
            snapInterval = 0.25f;
        }
        Vector3 offset{};
        if (axisIndex >= 0)
        {
            float amount = 0.0f;
            if (!ComputeWorldGizmoAxisAmount(m_dragState, ray, amount))
            {
                return;
            }
            offset = m_dragState.m_axis * SnapDragAmount(amount, snapInterval);
        }
        else if (_handleId >= 15 && _handleId <= 17)
        {
            Vector3 planeOffset;
            if (!ComputeWorldGizmoPlaneOffset(m_dragState, ray, planeOffset))
            {
                return;
            }
            const int normalIndex = _handleId - 15;
            for (int index = 0; index < 3; ++index)
            {
                if (index == normalIndex)
                {
                    continue;
                }
                const Vector3 axis = m_dragState.m_frame.m_basis.m_axes[index];
                offset += axis * SnapDragAmount(planeOffset.Dot(axis), snapInterval);
            }
        }
        else
        {
            return;
        }
        objectData.m_position = m_dragStartObject.m_position + offset;
    }
    else if (mode == GIZMO_MODE::ROTATE && (axisIndex >= 0 || _handleId == 14))
    {
        float snapInterval = 0.0f;
        if (isSnap)
        {
            snapInterval = 15.0f;
        }
        const float angle = SnapDragAmount(ComputeWorldGizmoRotationDegrees(m_dragState, mouse), snapInterval);
        objectData.m_rotationDegrees = ComposeEulerDegreesWithAxisRotation(m_dragStartObject.m_rotationDegrees, m_dragState.m_axis, angle);
    }
    else if (mode == GIZMO_MODE::SCALE)
    {
        float amount = 0.0f;
        if (_handleId == 13)
        {
            const ImVec2 total = m_gizmo.DragTotalScreen();
            amount = (total.x - total.y) * 0.01f;
        }
        else
        {
            if (axisIndex < 0)
            {
                return;
            }
            if (!ComputeWorldGizmoAxisAmount(m_dragState, ray, amount))
            {
                return;
            }
        }
        float snapInterval = 0.0f;
        if (isSnap)
        {
            snapInterval = 0.1f;
        }
        amount = SnapDragAmount(amount, snapInterval);
        objectData.m_scale = m_dragStartObject.m_scale;
        float* scale = &objectData.m_scale.x;
        for (int index = 0; index < 3; ++index)
        {
            if (_handleId == 13 || index == axisIndex)
            {
                scale[index] = (std::max)(scale[index] + amount, 0.01f);
            }
        }
    }
    ApplyObjectData(static_cast<std::size_t>(m_selectedIndex));
}

/** @brief Undo/Redoショートカットを処理します。 */
void MapEditorSystem::HandleHistoryShortcuts()
{
    // テキスト編集や継続中のドラッグへ、履歴の巻き戻しを割り込ませません。
    if (ImGui::GetIO().WantTextInput || m_gizmo.IsDragging())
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
        isChanged = m_history.Undo(m_mapData);
    }
    else if (keyboard.IsPressed('Y'))
    {
        isChanged = m_history.Redo(m_mapData);
    }
    if (isChanged)
    {
        RebuildWorldObjects();
    }
}

/** @brief 指定スクリーン点で最前面のマップ要素を選択します。 */
void MapEditorSystem::PickObject(ImVec2 _screenPoint)
{
    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    const DirectX::XMFLOAT4X4 view = camera.GetView(false);
    const DirectX::XMFLOAT4X4 projection = camera.GetProj(false);
    const ImVec2 screenSize(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    const ImVec2 viewportPosition = ImGui::GetMainViewport()->Pos;
    const ImVec2 clientPoint(_screenPoint.x - viewportPosition.x, _screenPoint.y - viewportPosition.y);
    const EditorRay ray = ScreenPointToRay(view, projection, clientPoint, screenSize);
    float nearestDistance = (std::numeric_limits<float>::max)();
    int nearestIndex = -1;
    for (std::size_t index = 0; index < m_mapData.m_objects.size(); ++index)
    {
        const MapObjectData& objectData = m_mapData.m_objects[index];
        float distance = 0.0f;
        // プリミティブの単位サイズは1.0（半径0.5）なので、表示スケールの半分をOBB半径にします。
        const Vector3 halfExtents = GetDisplayScale(objectData) * 0.5f;
        const bool isIntersecting = RayIntersectsObb(ray, objectData.m_position, MakeQuaternion(objectData.m_rotationDegrees), halfExtents, distance);
        if (isIntersecting && distance < nearestDistance)
        {
            nearestDistance = distance;
            nearestIndex = static_cast<int>(index);
        }
    }
    m_selectedIndex = nearestIndex;
    UpdateSelectionAppearance();
}

bool MapEditorSystem::HasUnsavedChanges() const
{
    const auto& a = m_mapData.m_lighting;
    const auto& b = m_savedMapData.m_lighting;
    auto same3 = [](const auto& _x, const auto& _y) { return _x.x == _y.x && _x.y == _y.y && _x.z == _y.z; };
    return m_mapFilePath != m_savedMapPath ||
           CalculateMapFingerprint(m_mapData) != CalculateMapFingerprint(m_savedMapData) ||
           !same3(a.m_direction, b.m_direction) || !same3(a.m_color, b.m_color) || !same3(a.m_ambientColor, b.m_ambientColor) ||
           a.m_intensity != b.m_intensity || a.m_ambientIntensity != b.m_ambientIntensity ||
           a.m_specularPower != b.m_specularPower || a.m_specularIntensity != b.m_specularIntensity ||
           a.m_isShadowEnabled != b.m_isShadowEnabled;
}

bool MapEditorSystem::RequestMapChange(const std::string& _path)
{
    if (!m_isVisible)
    {
        return false;
    }
    CancelMapChange();
    CancelGizmoDrag();
    if (HasUnsavedChanges())
    {
        m_confirmMapPath = _path;
        return true;
    }
    return BeginMapChange(_path);
}

bool MapEditorSystem::ConfirmMapChange(bool _saveChanges)
{
    if (m_confirmMapPath.empty())
    {
        return false;
    }
    // 保存を選んで失敗した場合は、未保存の編集を残して切り替えを止めます。
    bool isMapSaved = true;
    if (_saveChanges)
    {
        isMapSaved = SaveMap();
    }
    if (!isMapSaved)
    {
        return false;
    }
    const auto path = std::exchange(m_confirmMapPath, {});
    return BeginMapChange(path);
}

bool MapEditorSystem::BeginMapChange(const std::string& _path)
{
    MapData candidate;
    std::string error;
    if (!MapCatalog::Load(_path, candidate, error))
    {
        m_statusMessage = error;
        return false;
    }
    m_pendingMap = std::move(candidate);
    m_pendingMapPath = _path;
    m_mapLoadIndex = 0;
    m_statusMessage = "Loading: " + m_pendingMap->m_name;
    return true;
}

void MapEditorSystem::CancelMapChange()
{
    const bool pending = IsMapLoading() || NeedsMapConfirmation();
    // 仮ロードした物体だけを破棄し、編集中のマップは残します。
    for (auto id : m_stagedMapIds)
    {
        m_world.DestroyObject(id);
    }
    m_world.DestroyObjectProcess();
    m_stagedMapIds.clear();
    m_pendingMap.reset();
    m_pendingMapPath.clear();
    m_confirmMapPath.clear();
    m_mapLoadIndex = 0;
    if (pending)
    {
        m_statusMessage = "Cancelled. Current map and edits retained.";
    }
}

void MapEditorSystem::AdvanceMapChange()
{
    if (!m_pendingMap)
    {
        return;
    }
    const auto end = (std::min)(m_mapLoadIndex + 8, m_pendingMap->m_objects.size());
    for (; m_mapLoadIndex < end; ++m_mapLoadIndex)
    {
        const auto& data = m_pendingMap->m_objects[m_mapLoadIndex];
        auto id = CreateWorldObject(data, true, true);
        if (!IsValidObjectId(id))
        {
            const auto error = "Could not load model: " + data.m_modelPath;
            CancelMapChange();
            m_statusMessage = error;
            return;
        }
        m_stagedMapIds.push_back(id);
    }
    // 全要素の準備が揃うまでは、表示中のマップを破棄しません。
    if (m_mapLoadIndex < m_pendingMap->m_objects.size())
    {
        return;
    }
    for (auto id : m_objectIds)
    {
        m_world.DestroyObject(id);
    }
    m_world.DestroyObjectProcess();
    m_objectIds = std::move(m_stagedMapIds);
    m_stagedMapIds.clear();
    m_mapData = std::move(*m_pendingMap);
    m_pendingMap.reset();
    m_mapFilePath = std::move(m_pendingMapPath);
    m_loadedMapPath = m_mapFilePath;
    m_savedMapData = m_mapData;
    m_savedMapPath = m_mapFilePath;
    for (auto id : m_objectIds)
    {
        if (auto* object = m_world.FindObject(id))
        {
            if (auto* renderer = object->GetComponent<RendererComponent>())
            {
                renderer->SetEnabled(true);
            }
        }
    }
    m_runtime.GetRenderSystem().SetSceneLighting(m_mapData.m_lighting);
    m_history.Clear();
    m_selectedIndex = -1;
    m_isPropertyEditing = false;
    m_isLightingEditing = false;
    m_statusMessage = "Ready: " + m_mapData.m_name;
}

void MapEditorSystem::RenderMapSelector()
{
    const char* unsavedLabel = "";
    if (HasUnsavedChanges())
    {
        unsavedLabel = " * unsaved";
    }
    ImGui::Text("LOADED: %s%s", m_mapData.m_name.c_str(), unsavedLabel);
    if (ImGui::BeginCombo("MAP##Catalog", MapCatalog::Label(m_loadedMapPath)))
    {
        for (const auto& entry : MapCatalog::Entries)
        {
            if (ImGui::Selectable(entry.m_name, m_loadedMapPath == entry.m_path))
            {
                RequestMapChange(entry.m_path);
            }
        }
        ImGui::EndCombo();
    }
    if (NeedsMapConfirmation())
    {
        ImGui::OpenPopup("Unsaved map changes");
    }
    ImGui::SetNextWindowSize(ImVec2(500.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Unsaved map changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("Save your current map before switching?");
        ImGui::TextWrapped("%s", m_mapFilePath.c_str());
        if (ImGui::Button("Save and switch"))
        {
            if (ConfirmMapChange(true))
            {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard and switch"))
        {
            ConfirmMapChange(false);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
        {
            CancelMapChange();
            ImGui::CloseCurrentPopup();
        }
        ImGui::TextWrapped("%s", m_statusMessage.c_str());
        ImGui::EndPopup();
    }
    if (IsMapLoading())
    {
        ImGui::ProgressBar(static_cast<float>(m_mapLoadIndex) / static_cast<float>(m_pendingMap->m_objects.size()));
        if (ImGui::Button("CANCEL MAP LOAD"))
        {
            CancelMapChange();
        }
    }
    ImGui::TextWrapped("%s", m_statusMessage.c_str());
    ImGui::Separator();
}
