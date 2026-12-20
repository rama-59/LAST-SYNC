#include "ClientRuntime.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "06-World/GameObject.h"
#include <algorithm>
#include <cmath>

namespace
{
    constexpr std::uint32_t TARGET_SCAN_TICKS = 10;
    constexpr std::uint32_t REACTION_TICKS = 15;
    constexpr float TARGET_RANGE = 100.0f;
}

// プレイヤーと接続をそのまま使い、切り替え前の押下やマウス移動は持ち越しません。
void ClientRuntime::SetBotControlled(bool enabled)
{
    if (enabled == IsBotControlled() || (enabled && m_isMatchEnded)) return;
    if (enabled)
    {
        m_autoInput.SetStrafeEnabled(false);
        m_bot.emplace();
    }
    else
    {
        m_bot.reset();
    }

    ClearPlayerActionInput();
    m_isPreviousCursorPositionAvailable = false;
    m_isFirstPersonCursorCaptured = false;
}

// 端末上に届いた相手とマップから本人の操作を決定します。位置・弾数・命中結果は書き換えません。
void ClientRuntime::UpdateBotInput()
{
    ClearPlayerActionInput();
    auto* local = m_world.FindObject(m_localPlayerObjectId);
    if (!m_bot || !local || m_inputMode != CLIENT_INPUT_MODE::GAMEPLAY || m_isFreeCameraMode ||
        !m_isMatchStarted || m_isMatchEnded || m_isMatchPaused || m_isLocalPlayerDead ||
        (m_connection && (m_connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTED ||
            m_connection->GetTimeSinceLastServerPacket() > std::chrono::seconds(1)))) return;
    const auto* self = GetPlayerState(*local);
    if (!self || self->m_lifeState != PLAYER_LIFE_STATE::ALIVE) return;

    auto& bot = *m_bot;
    auto& camera = m_renderSystem.GetCamera();
    const auto position = local->GetTransform().m_position;
    const auto& motion = GetPlayerMotionState(*local);
    const float eyeOffset = PlayerPresentation::GetVisualViewOffset(PlayerBody::CrouchWeight(motion.m_crouchStep));
    const auto eye = position + Vector3{0, eyeOffset, 0};
    const auto view = camera.GetHorizontalForward();
    const auto& field = m_simulation.GetStaticFieldCollision();
    if (bot.tick == 0)
    {
        bot.heading = camera.GetYawDegrees();
        bot.lastPosition = position;
    }

    const Vector3 delta = UpdateBotTarget(self->m_clientIdValue, eye, view);
    const bool tracking = IsValidObjectId(bot.target);
    const bool reload = self->m_currentAmmo == 0 || (!tracking && self->m_currentAmmo < AmmoTuning::MAGAZINE_SIZE / 2);
    m_isReloadRequested = reload && !self->m_isReloading;
    float pitch = 0.0f;
    Vector3 move{};
    if (tracking)
    {
        // 横移動を続け、相手との距離に応じて前後の移動を加えます。
        const float distance = std::hypot(delta.x, delta.z);
        const Vector3 forward{delta.x / distance, 0, delta.z / distance};
        const float side = ((bot.tick / 75 + self->m_clientIdValue) % 2) ? 1.0f : -1.0f;
        move = Vector3{forward.z, 0, -forward.x} * side;
        if (distance > 15.0f) move += forward;
        else if (distance < 4.0f) move -= forward;
        move.Normalize();
        bot.heading = DirectX::XMConvertToDegrees(std::atan2(delta.x, delta.z));
        pitch = DirectX::XMConvertToDegrees(std::atan2(delta.y, distance));
        m_isCrouchHeld = bot.tick % 180 >= 135 && distance < 20.0f;
        m_isAttackRequested = bot.tick - bot.acquiredAt >= REACTION_TICKS && !reload && !self->m_isReloading &&
            std::abs(std::remainder(bot.heading - camera.GetYawDegrees(), 360.0f)) < 3.0f &&
            std::abs(pitch - camera.GetPitchDegrees()) < 3.0f;
    }
    else
    {
        // 相手が見えない間は巡回し、壁に止められたときは進行方向を変えます。
        if (bot.tick % 30 == 0)
        {
            const bool stuck = bot.tick > 0 && (position - bot.lastPosition).LengthSquared() < .25f;
            if (stuck || bot.tick % 180 == 150)
                bot.heading = std::remainder(bot.heading + (stuck ? 110.0f : 65.0f), 360.0f);
            bot.lastPosition = position;
        }
        const float angle = DirectX::XMConvertToRadians(bot.heading);
        move = {std::sin(angle), 0, std::cos(angle)};
        m_isSprintHeld = bot.tick % 180 < 90 && !self->m_isReloading;
    }

    // 足場が途切れる方向には進み続けません。見回す速さは固定更新ごとに制限します。
    if (motion.m_isGrounded && field.GetColliderCount() > 0 &&
        !field.ResolvePlayerMovementWithState(position + move, {0, -1.2f, 0}, motion.m_crouchStep).m_isGrounded)
    {
        move = {};
        if (!tracking) bot.heading = std::remainder(bot.heading + 90.0f, 360.0f);
    }
    m_moveX = move.x;
    m_moveZ = move.z;
    camera.Rotate(std::clamp(std::remainder(bot.heading - camera.GetYawDegrees(), 360.0f), -4.0f, 4.0f),
                  std::clamp(pitch - camera.GetPitchDegrees(), -3.0f, 3.0f));
    ++bot.tick;
}

// 追跡中の相手は毎回確認し、見失ったときだけ一定間隔で近い相手を探します。
Vector3 ClientRuntime::UpdateBotTarget(ClientId selfId, const Vector3& eye, const Vector3& view)
{
    auto& bot = *m_bot;
    // 視野内で、描画位置まで壁のない生存者だけを候補にします。チーム未確定時は待ちます。
    const auto visible = [&](const GameObject& object, Vector3& delta)
    {
        if (object.GetId() == m_localPlayerObjectId || object.IsDestroyRequested()) return false;
        const auto* state = GetPlayerState(object);
        if (!state || state->m_lifeState != PLAYER_LIFE_STATE::ALIVE || state->m_clientIdValue == selfId)
            return false;
        if (m_matchStatus.mode != 0 && m_matchStatus.GetRelation(state->m_clientIdValue) != MatchStatus::Relation::Enemy)
            return false;
        auto center = object.GetRenderTransform().m_position;
        center.y += PlayerBody::HalfHeightAtStep(GetPlayerMotionState(object).m_crouchStep) - PlayerBody::GetHalfHeight();
        delta = center - eye;
        const float distance = std::hypot(delta.x, delta.z);
        return distance > 0.1f && view.x * delta.x + view.z * delta.z >= distance * 0.5f &&
            !m_nametagOcclusion.IsOccluded(eye, center);
    };
    Vector3 delta{};
    const auto* target = m_world.FindObject(bot.target);
    if (!target || !visible(*target, delta))
    {
        bot.target = INVALID_OBJECT_ID;
        // 全体探索は毎秒6回に抑え、選択後の視認判定は毎Tick行います。
        if (bot.tick % TARGET_SCAN_TICKS == 0)
        {
            float nearestSquared = TARGET_RANGE * TARGET_RANGE;
            m_world.ForEachObject([&](const GameObject& object)
            {
                Vector3 candidate{};
                if (!visible(object, candidate) || candidate.LengthSquared() >= nearestSquared) return;
                nearestSquared = candidate.LengthSquared();
                bot.target = object.GetId();
                bot.acquiredAt = bot.tick;
                delta = candidate;
            });
        }
    }
    return delta;
}
