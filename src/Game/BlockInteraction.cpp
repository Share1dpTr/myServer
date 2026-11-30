#include "BlockInteraction.h"

#include "../World/PlayerPose.h"
#include "../World/World.h"

#include <algorithm>

namespace {

bool CanReachBlock(const PlayerPose& a_Pose, BlockPosition a_Block) {
    constexpr double EyeHeight     = 1.62;
    constexpr double CreativeReach = 5.0;

    // 取玩家眼睛到目标方块包围盒最近点的距离。
    const auto DistanceToAxis = [](double a_Eye, double a_BlockStart) { return a_Eye - std::clamp(a_Eye, a_BlockStart, a_BlockStart + 1.0); };
    const auto Dx             = DistanceToAxis(a_Pose.X, a_Block.X);
    const auto Dy             = DistanceToAxis(a_Pose.Y + EyeHeight, a_Block.Y);
    const auto Dz             = DistanceToAxis(a_Pose.Z, a_Block.Z);
    return (Dx * Dx + Dy * Dy + Dz * Dz) <= CreativeReach * CreativeReach;
}

}  // namespace

bool BlockInteraction::TryBreakBlockInCreative(World& a_World, const PlayerPose& a_Pose, BlockPosition a_Position,
                                              const BlockUpdateSubscription* a_Source) {
    return CanReachBlock(a_Pose, a_Position) && a_World.SetBlock(a_Position.X, a_Position.Y, a_Position.Z, BlockType::Air, a_Source);
}
