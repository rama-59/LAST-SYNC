#include <memory>

#include <exception>
#include <string>

#include "AnimationEditorSystem.h"
#include "MapEditorSystem.h"
#include "UiEditorSystem.h"
#include "02-Debug/CrashHandler.h"
#include "02-Debug/Logger.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKGameShared/Settings/PlayerBodySettingsSerializer.h"
#include "HKClientRuntime/Presentation/UI/Hud/HudState.h"
#include "12-Network/NullTransport.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

namespace
{
    /** @brief HKGameで現在表示する編集機能です。 */
    enum class EDITOR_MODE
    {
        MAP,
        UI,
        ANIMATION,
        PLAY,
    };

    /** @brief HKGameプレイモードのカメラと入力方式です。 */
    enum class PLAY_MODE
    {
        FIRST_PERSON,
        TOP_DOWN,
    };
}

/**
 * @brief HKGameをエディターとプレイテストの切替画面として起動します。
 * @return 正常終了時は0、初期化失敗時は1を返します。
 */
int main(int _argc, char** _argv)
{
    CrashHandler::Install();
    try
    {
    Logger::Info("[Game] HKGame editor start.");

    // 当たり判定のCapsule寸法は実戦と同じ設定ファイルから読み込みます。
    (void)PlayerBodySettingsSerializer::LoadAndApply();

    ClientRuntime runtime(std::make_unique<NullTransport>());
    if (!runtime.Initialize())
    {
        Logger::Error("[Game] Failed to initialize client runtime.");
        return 1;
    }

    runtime.GetRenderSystem().GetCamera().SetViewMode(CAMERA_VIEW_MODE::THIRD_PERSON);
    runtime.SetMenuInputActive(true);
    runtime.SetBuiltInDebugGuiVisible(false);
    std::string mapPath = "Data/Maps/Default.hkmap";
    if (_argc == 2 && std::string(_argv[1]).starts_with("--map="))
    {
        mapPath = std::string(_argv[1]).substr(6);
    }
    MapEditorSystem mapEditor(runtime, mapPath);
    mapEditor.Initialize();
    UiEditorSystem uiEditor(runtime, "Data/UI/Hud.hkui");
    AnimationEditorSystem animationEditor(runtime, "Data/Models/Characters/akai/Akai.fbx");
    bool isAnimationEditorInitialized = false;
    EDITOR_MODE editorMode = EDITOR_MODE::MAP;
    PLAY_MODE playMode = PLAY_MODE::FIRST_PERSON;
    runtime.SetDebugGuiExtension([&]()
    {
        EDITOR_MODE requestedMode = editorMode;
        PLAY_MODE requestedPlayMode = playMode;
        animationEditor.SetMainMenuBottom(0.0f);
        if (ImGui::BeginMainMenuBar())
        {
            if (ImGui::BeginMenu("エディタ##EditorMenu"))
            {
                if (ImGui::MenuItem("マップエディタ##MapEditorMenu", nullptr, editorMode == EDITOR_MODE::MAP))
                {
                    requestedMode = EDITOR_MODE::MAP;
                }
                if (ImGui::MenuItem("UIエディタ##UiEditorMenu", nullptr, editorMode == EDITOR_MODE::UI))
                {
                    requestedMode = EDITOR_MODE::UI;
                }
                if (ImGui::MenuItem("アニメーションエディタ##AnimationEditorMenu", nullptr, editorMode == EDITOR_MODE::ANIMATION))
                {
                    requestedMode = EDITOR_MODE::ANIMATION;
                }
                if (ImGui::MenuItem("プレイモード##PlayModeMenu", nullptr, editorMode == EDITOR_MODE::PLAY))
                {
                    requestedMode = EDITOR_MODE::PLAY;
                }
                ImGui::EndMenu();
            }
            animationEditor.SetMainMenuBottom(
                ImGui::GetWindowPos().y + ImGui::GetWindowSize().y);
            ImGui::EndMainMenuBar();
        }

        if (editorMode == EDITOR_MODE::PLAY)
        {
            const bool isPlayWindowVisible = ImGui::Begin("プレイモード##PlayMode");
            if (isPlayWindowVisible)
            {
                ImGui::TextUnformatted("実際のHUDとプレイヤーを表示するテストモードです。");
                if (ImGui::RadioButton("一人称##FirstPersonPlay", playMode == PLAY_MODE::FIRST_PERSON))
                {
                    requestedPlayMode = PLAY_MODE::FIRST_PERSON;
                }
                ImGui::SameLine();
                if (ImGui::RadioButton("俯瞰##TopDownPlay", playMode == PLAY_MODE::TOP_DOWN))
                {
                    requestedPlayMode = PLAY_MODE::TOP_DOWN;
                }
                ImGui::SeparatorText("操作");
                if (playMode == PLAY_MODE::FIRST_PERSON)
                {
                    ImGui::TextUnformatted("WASD: プレイヤー移動 / マウス: 視点 / 左クリック: 射撃 / R: リロード");
                }
                else
                {
                    ImGui::TextUnformatted("WASD: カメラ移動 / 右ドラッグ: カメラ回転 / Q,E: ズーム");
                    ImGui::TextUnformatted("矢印: プレイヤー移動 / Space,Shift: カメラ上下");
                }
                const PlayerStateSnapshot* player = runtime.GetLocalPlayerSnapshot();
                if (player != nullptr)
                {
                    ImGui::Text("プレイヤー位置: (%.2f, %.2f, %.2f)",
                        player->m_position.x, player->m_position.y, player->m_position.z);
                    ImGui::Text("HP: %u   弾数: %u", player->m_hp, player->m_currentAmmo);
                }
            }
            ImGui::End();
        }

        const bool isEditorModeChanged = requestedMode != editorMode;
        const bool isPlayModeChanged = editorMode == EDITOR_MODE::PLAY
            && requestedPlayMode != playMode;
        if (isEditorModeChanged || isPlayModeChanged)
        {
            if (editorMode == EDITOR_MODE::PLAY && requestedMode != EDITOR_MODE::PLAY)
            {
                runtime.StopOfflinePlaySession();
            }

            // 別の編集モードへ移る際は、途中のマップ切り替えを持ち越しません。
            if (isEditorModeChanged)
            {
                mapEditor.CancelMapChange();
            }
            editorMode = requestedMode;
            if (editorMode == EDITOR_MODE::PLAY)
            {
                playMode = requestedPlayMode;
            }

            mapEditor.SetVisible(editorMode == EDITOR_MODE::MAP || editorMode == EDITOR_MODE::PLAY);
            if (editorMode == EDITOR_MODE::ANIMATION)
            {
                if (!isAnimationEditorInitialized)
                {
                    isAnimationEditorInitialized = animationEditor.Initialize();
                }
                if (isAnimationEditorInitialized)
                {
                    animationEditor.SetVisible(true);
                }
            }
            else if (isAnimationEditorInitialized)
            {
                animationEditor.SetVisible(false);
            }
            if (editorMode == EDITOR_MODE::UI)
            {
                uiEditor.Initialize();
            }
            else
            {
                uiEditor.Shutdown();
            }

            if (editorMode == EDITOR_MODE::PLAY)
            {
                // 保存の有無にかかわらず、現在の編集内容をPlay開始時の衝突と開始地点へ使います。
                const MapData& playMapData = mapEditor.GetMapData();
                Vector3 playSpawnPosition{ 0.0f, 1.0f, 0.0f };
                float playSpawnYawDegrees = 0.0f;
                runtime.GetSimulation().LoadStaticField(playMapData);
                for (const MapObjectData& objectData : playMapData.m_objects)
                {
                    if (objectData.m_type == MAP_OBJECT_TYPE::PLAYER_SPAWN)
                    {
                        playSpawnPosition = objectData.m_position;
                        playSpawnYawDegrees = objectData.m_rotationDegrees.y;
                        break;
                    }
                }
                if (runtime.StartOfflinePlaySession(playSpawnPosition, playSpawnYawDegrees))
                {
                    runtime.SetWorldGridVisible(true);
                    runtime.GetHudSystem().SetForcedState(HUD_STATE::ALIVE);
                    SceneCamera& camera = runtime.GetRenderSystem().GetCamera();
                    if (playMode == PLAY_MODE::FIRST_PERSON)
                    {
                        runtime.SetFreeCameraMode(false);
                        runtime.SetCameraFollowEnabled(true);
                        runtime.SetMenuInputActive(false);
                        camera.SetViewMode(CAMERA_VIEW_MODE::FIRST_PERSON);
                    }
                    else
                    {
                        runtime.SetFreeCameraMode(true);
                        runtime.SetCameraFollowEnabled(false);
                        runtime.SetMenuInputActive(false);
                        camera.SetViewMode(CAMERA_VIEW_MODE::THIRD_PERSON);
                        camera.Rotate(0.0f, -55.0f - camera.GetPitchDegrees());
                    }
                    runtime.RefreshLocalPlayerViewMode();
                }
            }
            else
            {
                runtime.SetFreeCameraMode(false);
                runtime.SetMenuInputActive(true);
                runtime.GetHudSystem().SetForcedState(std::nullopt);
            }
        }

        if (editorMode == EDITOR_MODE::MAP)
        {
            mapEditor.RenderGui();
        }
        else if (editorMode == EDITOR_MODE::UI)
        {
            uiEditor.RenderGui();
        }
        else if (editorMode == EDITOR_MODE::ANIMATION)
        {
            animationEditor.RenderGui();
        }
    });

    runtime.Run();
    runtime.StopOfflinePlaySession();
    uiEditor.Shutdown();
    if (isAnimationEditorInitialized)
    {
        animationEditor.Shutdown();
    }
    runtime.SetMenuInputActive(false);

        Logger::Info("[Game] HKGame editor end.");
        return 0;
    }
    catch (const std::exception& exception)
    {
        Logger::Fatal(std::string("[Game] Unhandled std::exception: ") + exception.what());
        return 1;
    }
    catch (...)
    {
        Logger::Fatal("[Game] Unhandled non-standard exception.");
        return 1;
    }
}
