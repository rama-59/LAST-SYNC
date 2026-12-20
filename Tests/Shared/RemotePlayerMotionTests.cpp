#include <cassert>
#include <limits>
#include <string_view>

#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"

int main()
{
    RemotePlayerMotionEstimate motion;
    PlayerJumpAnimationState jump;
    const auto advance = [&]()
    {
        PlayerAnimationResolver::AdvanceJumpAnimation(
            jump, 0.05f, motion.isInitialized, true, motion.isGrounded,
            motion.verticalVelocity, false, true);
    };

    // マップ未読込では推定値を使わず、落下姿勢を選ばない。
    PlayerAnimationResolver::EstimateRemoteMotion(motion, 0.0f, 0.0f, 0.05f, false, false, false);
    assert(!motion.isInitialized);
    PlayerAnimInput input;
    input.m_isMotionInitialized = motion.isInitialized;
    assert(std::string_view(PlayerAnimationResolver::Resolve(input).m_clip) == "Idle");

    // 床の上で待機し、水平移動しても接地を維持する。
    PlayerAnimationResolver::EstimateRemoteMotion(motion, 0.0f, 0.0f, 0.05f, false, true, true);
    advance();
    assert(motion.isGrounded);
    assert(jump.m_phase == PLAYER_JUMP_ANIMATION_PHASE::NONE);
    PlayerAnimationResolver::EstimateRemoteMotion(motion, 0.0f, 0.2f, 0.05f, true, true, true);
    advance();
    assert(motion.isGrounded);
    input.m_isMotionInitialized = motion.isInitialized;
    input.m_isGrounded = motion.isGrounded;
    input.m_horizontalSpeed = 4.0f;
    assert(std::string_view(PlayerAnimationResolver::Resolve(input).m_clip) == "Run");

    // 床の吸着範囲内でも上昇速度から離陸し、空中で落下へ移る。
    PlayerAnimationResolver::EstimateRemoteMotion(motion, 0.15f, 0.15f, 0.05f, true, true, true);
    advance();
    assert(!motion.isGrounded);
    assert(jump.m_phase == PLAYER_JUMP_ANIMATION_PHASE::JUMP);
    PlayerAnimationResolver::EstimateRemoteMotion(motion, -0.2f, 0.2f, 0.05f, true, true, false);
    PlayerAnimationResolver::EstimateRemoteMotion(motion, -0.2f, 0.2f, 0.05f, true, true, false);
    advance();
    assert(!motion.isGrounded);
    assert(jump.m_phase == PLAYER_JUMP_ANIMATION_PHASE::FALL);
    PlayerAnimationResolver::EstimateRemoteMotion(motion, -0.05f, 0.05f, 0.05f, true, true, true);
    advance();
    assert(motion.isGrounded);
    assert(jump.m_phase == PLAYER_JUMP_ANIMATION_PHASE::LAND);

    // ワープや不正な時間は速度に反映せず、次回から新しい位置を基準にする。
    PlayerAnimationResolver::EstimateRemoteMotion(motion, 3.0f, 3.0f, 0.05f, true, true, true);
    assert(motion.verticalVelocity == 0.0f);
    PlayerAnimationResolver::EstimateRemoteMotion(
        motion, 1.0f, 1.0f, std::numeric_limits<float>::quiet_NaN(), true, true, true);
    assert(motion.verticalVelocity == 0.0f);
}
