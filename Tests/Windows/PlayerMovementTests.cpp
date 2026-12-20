#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include "HKGameShared/World/Map/MapData.h"
#include "HKGameShared/World/Simulation.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "13-Render/Core/SkinnedModelInstance.h"

namespace
{
    // 判定に失敗した条件を表示してテストを終了します。
    void Require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // GoBattleと同じ床、遮蔽物、天井でクライアント予測の移動結果を検証します。
    void CheckMovement()
    {
        MapData map;
        auto& floor = map.m_objects.emplace_back();
        floor.m_position = {0, -0.5f, 0};
        floor.m_scale = {40, 1, 40};
        StaticFieldCollision field;
        field.Build(map);
        PlayerCommand command;
        command.m_moveX = 1;
        for (float speed : {5.0f, 3.0f, 7.5f, 2.5f})
        {
            Transform transform;
            transform.m_position = {0, 1, 0};
            PlayerMotionState motion;
            command.m_aim = speed == 3.0f;
            command.m_crouch = speed == 2.5f;
            command.m_sprint = speed == 7.5f;
            for (int i = 0; i < 60; ++i)
                Simulation::ApplyPlayerCommandToTransform(transform, motion, command, 1.0f / 60, &field);
            Require(motion.m_isGrounded && std::abs(transform.m_position.x - speed) < 0.001f
                && std::abs(transform.m_position.y - 1) < 0.001f, "movement speed or foot height");
        }
        auto& obstacle = map.m_objects.emplace_back();
        obstacle.m_isGround = false;
        command.m_crouch = false;
        command.m_sprint = true;
        for (float height : {1.1f, 1.4f, 2.6f})
        {
            obstacle.m_position = {0, height / 2, 0};
            obstacle.m_scale = {1.4f, height, 5};
            field.Build(map);
            Transform transform;
            transform.m_position = {-3, 1, 0};
            PlayerMotionState motion;
            for (int i = 0; i < 80; ++i)
                Simulation::ApplyPlayerCommandToTransform(transform, motion, command, 1.0f / 60, &field);
            Require((transform.m_position.x > 1.1f) == (height < 2), "vault obstacle");
        }
        // 歩ける斜面を低い壁として扱わないことを確認します。
        MapData slope;
        auto& ramp = slope.m_objects.emplace_back();
        ramp.m_position = {0, -0.5f, 0};
        ramp.m_scale = {12, 1, 6};
        ramp.m_rotationDegrees.z = 12;
        field.Build(slope);
        Transform climbing;
        climbing.m_position = {0, 1, 0};
        PlayerMotionState uphill;
        for (int i = 0; i < 24; ++i)
        {
            Simulation::ApplyPlayerCommandToTransform(climbing, uphill, command, 1.0f / 60, &field);
            Require(uphill.m_isGrounded && uphill.m_verticalVelocity <= 0, "jumped uphill");
        }
        Require(climbing.m_position.y > 1.4f, "uphill traversal");
        obstacle.m_position = {0, 1.65f, 0};
        obstacle.m_scale = {2, .3f, 3};
        field.Build(map);
        Transform transform;
        transform.m_position = {-2, 1, 0};
        PlayerMotionState motion;
        for (int i = 0; i < 96; ++i)
        {
            command.m_crouch = i < 48;
            Simulation::ApplyPlayerCommandToTransform(transform, motion, command, 1.0f / 60, &field);
            if (i == 48) Require(motion.m_isCrouching && !motion.m_isSprinting, "stood inside ceiling");
        }
        Require(!motion.m_isCrouching && motion.m_isSprinting && transform.m_position.x > 1.5f, "exit ceiling");
    }

    // サーバーと同じ入力反転で高さが連続し、足元が動かないことを検証します。
    void CheckCrouchCollision()
    {
        MapData map;
        auto& floor = map.m_objects.emplace_back();
        floor.m_position = {0, -0.5f, 0};
        floor.m_scale = {40, 1, 40};
        StaticFieldCollision field;
        field.Build(map);
        Transform transform;
        transform.m_position = {0, 1, 0};
        PlayerMotionState motion;
        PlayerCommand command;
        for (float target : {6.0f, 3.0f, 12.0f, 0.0f})
        {
            while (motion.m_crouchStep != target)
            {
                command.m_crouch = motion.m_crouchStep < target;
                const float next = motion.m_crouchStep + (command.m_crouch ? 1.0f : -1.0f);
                Simulation::ApplyPlayerCommandToTransform(transform, motion, command, 1.0f / 60, &field);
                Require(motion.m_crouchStep == next && motion.m_isGrounded &&
                    std::abs(transform.m_position.y - 1) < .0001f, "crouch feet or reversal");
            }
            const float expected = target == 6 ? .825f : target == 3 ? .9453125f : target == 12 ? .65f : 1.0f;
            Require(std::abs(PlayerBody::HalfHeightAtStep(target) - expected) < .00001f, "crouch collision height");
        }
    }

    // 本人座標の1mm丸めで床と僅かに重なっても、Ctrlを離したTickのジャンプを失わないことを検証します。
    void CheckRoundedStand()
    {
        Require(PlayerBody::Set({0.4f, 1.0000267f}), "body");
        MapData map;
        auto& floor = map.m_objects.emplace_back();
        floor.m_position = {0, -0.5f, 0};
        floor.m_scale = {12, 1, 12};
        StaticFieldCollision field;
        field.Build(map);
        Transform transform;
        transform.m_position = {0, 1, 0};
        PlayerMotionState motion{0, true, true, true, false, 12.0f};
        PlayerCommand command;
        command.m_jump = true;
        Simulation::ApplyPlayerCommandToTransform(transform, motion, command, 1.0f / 60, &field);
        PlayerBody::Reset();
        Require(!motion.m_isCrouching && motion.m_verticalVelocity > 0, "lost jump on rounded floor");
    }

    // リロード開始・継続中の照準と専用モーションの有無による姿勢補正を確認します。
    void CheckActions()
    {
        PlayerCommand command;
        command.m_aim = command.m_reload = true;
        command.ResolveAim(false, AmmoTuning::MAGAZINE_SIZE, true);
        Require(command.m_aim, "full magazine cancelled aim");
        command.ResolveAim(false, 10, true);
        Require(!command.m_aim, "manual reload kept aim");
        command.m_reload = false;
        command.m_aim = true;
        command.ResolveAim(true, 10, true);
        Require(!command.m_aim, "reload kept aim");
        command.m_attack = command.m_aim = true;
        command.ResolveAim(false, 0, true);
        Require(!command.m_aim, "automatic reload kept aim");
        using PlayerAnimationResolver::ResolveCrouchIKWeight;
        using Phase = PLAYER_JUMP_ANIMATION_PHASE;
        for (const auto* clip : {"Walk", "AimIdle", "Reload"})
        {
            Require(ResolveCrouchIKWeight(0.5f, true, Phase::NONE, clip) == 0.5f, "crouch fallback");
        }
        for (const auto* clip : {"CrouchIdle", "CrouchWalk", "AimCrouchIdle", "AimCrouchWalk"})
        {
            Require(ResolveCrouchIKWeight(1, true, Phase::NONE, clip) == 0, "double crouch");
        }
        Require(ResolveCrouchIKWeight(0, true, Phase::NONE, "Walk") == 0, "standing");
        Require(ResolveCrouchIKWeight(1, false, Phase::NONE, "Idle") == 0, "airborne fallback");
        Require(ResolveCrouchIKWeight(1, true, Phase::LAND, "Idle") == 0, "landing fallback");
    }

    // 同じ走り素材でダッシュを開始・解除し、再生位置と歩調を確認します。
    void CheckSprintPlayback()
    {
        using PlayerAnimationResolver::ResolvePlayback;
        auto model = std::make_shared<Model>();
        Require(model->LoadAnimationOnly("Data/Models/Characters/akai/Akai.fbx"), "sprint skeleton");
        Require(model->LoadAnimation("Data/Models/Characters/Anim/Jog_Forward.fbx", "Run", true, true), "run animation");
        SkinnedModelInstance skin(model);
        Require(skin.PlayClip("Run", true), "run clip");
        SkinnedModelInstance reference(model);
        Require(reference.PlayClip("Run", true), "reference run");
        const int foot = model->FindBoneIndex("mixamorig:LeftFoot");
        Require(foot >= 0, "run foot missing");
        double expected = 0;
        for (bool sprint : {false, true, false})
        {
            const auto playback = ResolvePlayback("Run", "Run", model->FindClip("Run")->m_durationSeconds, sprint);
            for (int frame = 0; frame < 60; ++frame)
            {
                skin.CrossFadeTo("Run", true, playback.m_blendSeconds, playback.m_startTimeSeconds, playback.m_clipSpeed);
                skin.Update(1.0f / 60);
                expected += (sprint ? 1.5 : 1.0) / 60;
                reference.SetTime(expected);
                reference.Update(0);
                const auto offset = skin.GetGlobalPose()[foot].Translation() - reference.GetGlobalPose()[foot].Translation();
                Require(offset.Length() < 0.001f, "sprint foot pose");
            }
        }
        for (const auto* clip : {"Walk", "WalkLeft", "WalkRight", "WalkBack"})
            Require(ResolvePlayback(clip, clip, 1, true).m_clipSpeed == 1.5f, "directional sprint");
        for (const auto* clip : {"Idle", "Land", "Fall", "Reload", "CrouchWalk", "AimRun"})
            Require(ResolvePlayback(clip, clip, 1, true).m_clipSpeed == 1, "non-sprint clip");
        Require(ResolvePlayback("Jump", "Run", 1, true).m_clipSpeed == 1, "fallback clip");
        std::cout << "PASS sprint playback 1 -> 1.5 -> 1\n";
    }

    // しゃがみから離陸した場合も、実際のジャンプ素材の腰・膝・足首をそのまま使う。
    void CheckJumpPose()
    {
        using Phase = PLAYER_JUMP_ANIMATION_PHASE;
        struct JumpClip
        {
            const char* name;
            const char* file;
            Phase phase;
        };
        constexpr JumpClip CLIPS[] = {
            {"Jump", "Jump_Up.fbx", Phase::JUMP},
            {"Fall", "Jump_Loop.fbx", Phase::FALL},
            {"Land", "Jump_Down.fbx", Phase::LAND},
        };
        auto model = std::make_shared<Model>();
        Require(model->LoadAnimationOnly("Data/Models/Characters/akai/Akai.fbx"), "jump skeleton");
        for (const auto& clip : CLIPS)
        {
            const auto path = std::string("Data/Models/Characters/Anim/") + clip.file;
            Require(model->LoadAnimation(path.c_str(), clip.name, true, true), "jump animation");
            SkinnedModelInstance skin(model);
            Require(skin.PlayClip(clip.name, true), "jump clip");
            for (int frame = 0; frame < 30; ++frame)
            {
                skin.SetCrouchWeight(0);
                skin.SetTime(frame / 60.0);
                const auto reference = skin.GetGlobalPose();
                skin.SetCrouchWeight(1);
                skin.Update(0);
                const float weight = PlayerAnimationResolver::ResolveCrouchIKWeight(
                    1.0f, clip.phase == Phase::LAND, clip.phase, clip.name);
                Require(weight == 0, "crouch during jump");
                skin.SetCrouchWeight(weight);
                skin.Update(0);
                for (const auto* bone : {"mixamorig:Hips", "mixamorig:LeftLeg", "mixamorig:RightLeg",
                    "mixamorig:LeftFoot", "mixamorig:RightFoot"})
                {
                    const int joint = model->FindBoneIndex(bone);
                    Require(joint >= 0, "jump joint missing");
                    const auto offset = skin.GetGlobalPose()[joint].Translation() - reference[joint].Translation();
                    Require(offset.Length() < 0.001f, "jump pose changed by crouch");
                }
            }
            std::cout << "PASS Akai " << clip.name << " 30 frames\n";
        }
    }

    // フレームレートを変えても同じ時間で腰と目線が下がり、途中で離すとその位置から戻ることを確認します。
    void CheckCrouchTiming()
    {
        PlayerCrouchAnimation spawn;
        spawn.Advance(true, 0);
        Require(spawn.Weight() == 1, "spawn crouched");
        for (const int fps : {30, 60, 120})
        {
            PlayerCrouchAnimation pose;
            pose.Advance(false, 0);
            const float step = 1.0f / fps;
            for (int i = 0; i < fps / 10; ++i) pose.Advance(true, step);
            Require(std::abs(pose.Weight() - 0.5f) < .0001f, "midpoint");
            const float eye = PlayerPresentation::GetVisualViewOffset(pose.Weight());
            Require(eye > PlayerPresentation::GetViewAndFireHeightOffset(true) &&
                    eye < PlayerPresentation::GetViewAndFireHeightOffset(false), "eye jumped");
            pose.Advance(false, 0);
            Require(std::abs(pose.Weight() - 0.5f) < .0001f, "paused");
            pose.Advance(false, step);
            Require(pose.Weight() > 0 && pose.Weight() < 0.5f, "reversal");
            for (int i = 1; i < fps / 10; ++i) pose.Advance(false, step);
            Require(pose.Weight() < .0001f, "failed to reverse");
        }
    }

    // 実際のFBXで腰が下がり、足首が移動せず、立位へ復元できることを調べます。
    void CheckPose()
    {
        auto model = std::make_shared<Model>();
        Require(model->LoadAnimationOnly("Data/Models/Characters/akai/Akai.fbx"), "Akai skeleton");
        for (const auto* name : {"Idle", "Walk", "AimWalk"})
        {
            const std::string path = std::string("Data/Models/Characters/Anim/Akai_") + name + ".fbx";
            Require(model->LoadAnimation(path.c_str(), name, true, true), "animation");
            SkinnedModelInstance skin(model);
            Require(skin.PlayClip(name, true), "clip");
            skin.SetUpperBodyAimPitchDegrees(0, Vector3{-1, 0, 0});
            const int hips = model->FindBoneIndex("mixamorig:Hips");
            Require(hips >= 0, "hips");
            for (int frame = 0; frame < 60; ++frame)
            {
                skin.SetCrouching(false);
                skin.SetTime(frame / 60.0);
                const auto standing = skin.GetGlobalPose();
                Require(skin.SetCrouching(true), "unsupported legs");
                skin.Update(0);
                const auto& pose = skin.GetGlobalPose();
                Require(pose[hips].Translation().y < standing[hips].Translation().y - .1f, "hips not lowered");
                const float drop = standing[hips].Translation().y - pose[hips].Translation().y;
                PlayerCrouchAnimation blend;
                blend.Advance(false, 0);
                auto previous = standing;
                // 同じ歩行位相のまま屈伸だけを往復し、腰と膝の飛びや途中の足滑りを検出します。
                for (int i = 1; i <= 24; ++i)
                {
                    blend.Advance(i <= 12, 1.0f / 60);
                    Require(skin.SetCrouchWeight(blend.Weight()), "blend unsupported");
                    skin.Update(0);
                    const float lowered = standing[hips].Translation().y - pose[hips].Translation().y;
                    Require(std::abs(lowered / drop - blend.Weight()) < .0001f, "hip interpolation");
                    Require(std::abs(pose[hips].Translation().y - previous[hips].Translation().y) < drop * .13f, "hip snap");
                    for (const auto* side : {"mixamorig:Left", "mixamorig:Right"})
                    {
                        const int foot = model->FindBoneIndex(std::string(side) + "Foot");
                        const int knee = model->FindBoneIndex(std::string(side) + "Leg");
                        Require((pose[foot].Translation() - standing[foot].Translation()).Length() < .001f, "blend foot slip");
                        Require((pose[knee].Translation() - previous[knee].Translation()).Length() < drop * .25f, "knee snap");
                    }
                    previous = pose;
                }
                skin.SetCrouching(true);
                skin.Update(0);
                for (const auto* side : {"mixamorig:Left", "mixamorig:Right"})
                {
                    const int foot = model->FindBoneIndex(std::string(side) + "Foot");
                    const int knee = model->FindBoneIndex(std::string(side) + "Leg");
                    const int hip = model->FindBoneIndex(std::string(side) + "UpLeg");
                    Require((pose[foot].Translation() - standing[foot].Translation()).Length() < .001f, "ankle slipped");
                    for (int joint : {foot, hip})
                    {
                        const float before = (standing[joint].Translation() - standing[knee].Translation()).Length();
                        const float after = (pose[joint].Translation() - pose[knee].Translation()).Length();
                        Require(std::abs(before - after) < .001f, "leg length changed");
                    }
                }
                skin.SetCrouching(false);
                skin.Update(0);
                Require((pose[hips].Translation() - standing[hips].Translation()).Length() < .001f, "failed to stand");
            }
            std::cout << "PASS Akai " << name << " 60 frames\n";
        }
    }
}

// 描画デバイスを作らずに移動と姿勢のテストを実行します。
int main()
{
    try
    {
        CheckMovement();
        CheckRoundedStand();
        CheckActions();
        CheckCrouchCollision();
        CheckCrouchTiming();
        std::cout << "PASS rounded stand, reload and crouch fallback\n";
        std::cout << "PASS speeds, vault, slope and ceiling\n";
        CheckSprintPlayback();
        CheckJumpPose();
        CheckPose();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
