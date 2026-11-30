#pragma once

#include "../World/BlockPosition.h"

class World;
class BlockUpdateSubscription;
struct PlayerPose;

namespace BlockInteraction {

/**
 * @brief 尝试以创造模式破坏指定方块，成功时将其设置为空气。并通知 `a_World` 对应区块的所有的订阅者区块已经修改，并更新其待发送缓冲
 * @return 目标在交互距离和世界高度内时返回 true，目标原本是空气也视为成功。
 */
[[nodiscard]] bool TryBreakBlockInCreative(World&                         a_World,
                                           const PlayerPose&              a_Pose,
                                           BlockPosition                  a_Position,
                                           const BlockUpdateSubscription* a_Source = nullptr);

}  // namespace BlockInteraction
