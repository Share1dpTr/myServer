#pragma once

#include "../World/BlockPosition.h"

class World;
struct PlayerPose;

namespace BlockInteraction {

/**
 * @brief 尝试以创造模式破坏指定方块，成功时将其设置为空气。
 * @return 目标在交互距离和世界高度内时返回 true，目标原本是空气也视为成功。
 */
[[nodiscard]] bool TryBreakBlockInCreative(World& a_World, const PlayerPose& a_Pose, BlockPosition a_Position);

}  // namespace BlockInteraction
