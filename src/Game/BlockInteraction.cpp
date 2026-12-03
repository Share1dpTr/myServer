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

// 判断是否会与玩家碰撞
bool IntersectsPlayer(const PlayerPose& a_Pose, BlockPosition a_Block) {
    constexpr double HalfWidth = 0.3;
    constexpr double Height    = 1.8;
    return (a_Pose.X + HalfWidth > a_Block.X) && (a_Pose.X - HalfWidth < a_Block.X + 1.0) && (a_Pose.Y + Height > a_Block.Y) &&
           (a_Pose.Y < a_Block.Y + 1.0) && (a_Pose.Z + HalfWidth > a_Block.Z) && (a_Pose.Z - HalfWidth < a_Block.Z + 1.0);
}

}  // namespace

BlockPosition BlockInteraction::PlacementTarget(BlockPosition a_Clicked, BlockFace a_Face) {
    switch (a_Face) {
        case BlockFace::Down: --a_Clicked.Y; break;
        case BlockFace::Up: ++a_Clicked.Y; break;
        case BlockFace::North: --a_Clicked.Z; break;
        case BlockFace::South: ++a_Clicked.Z; break;
        case BlockFace::West: --a_Clicked.X; break;
        case BlockFace::East: ++a_Clicked.X; break;
    }
    return a_Clicked;
}

HotbarItem BlockInteraction::PickBlockInCreative(World& a_World, const PlayerPose& a_Pose, BlockPosition a_Position) {
    if (!CanReachBlock(a_Pose, a_Position)) { return {}; }
    return {a_World.GetBlock(a_Position.X, a_Position.Y, a_Position.Z).value_or(BlockType::Air)};
}

bool BlockInteraction::TryBreakBlockInCreative(World&                         a_World,
                                               const PlayerPose&              a_Pose,
                                               BlockPosition                  a_Position,
                                               const BlockUpdateSubscription* a_Source) {
    return CanReachBlock(a_Pose, a_Position) && a_World.SetBlock(a_Position, BlockType::Air, a_Source);
}

bool BlockInteraction::TryPlaceBlockInCreative(World&                         a_World,
                                               const PlayerPose&              a_Pose,
                                               BlockPosition                  a_Clicked,
                                               BlockPosition                  a_Target,
                                               HotbarItem                     a_Item,
                                               const BlockUpdateSubscription* a_Source) {
    return a_Item.Block != BlockType::Air && CanReachBlock(a_Pose, a_Clicked) && !IntersectsPlayer(a_Pose, a_Target) &&
           a_World.TryPlaceBlock(a_Clicked, a_Target, a_Item.Block, a_Source);
}
