#pragma once

#include "../World/BlockPosition.h"
#include "CreativeHotbar.h"

class World;
class BlockUpdateSubscription;
struct PlayerPose;

namespace BlockInteraction {

/**
 * @brief 计算玩家点击方块某一表面后，放置新方块所对应的相邻方块坐标。
 *
 * 下、上、北、南、西、东分别对应 Y-1、Y+1、Z-1、Z+1、X-1、X+1。
 * 该函数只进行坐标偏移，不检查目标是否为空、是否可放置或是否超出世界高度。
 *
 * @param a_Clicked 玩家点击的方块坐标。
 * @param a_Face 玩家点击的方块表面方向。
 * @return 位于被点击表面外侧的相邻方块坐标。
 */
[[nodiscard]] BlockPosition PlacementTarget(BlockPosition a_Clicked, BlockFace a_Face);

// 返回创造模式可选取(默认中键选取)的手持物。越界、够不到或目标为空气时返回空手。
[[nodiscard]] HotbarItem PickBlockInCreative(World& a_World, const PlayerPose& a_Pose, BlockPosition a_Position);

/**
 * @brief 尝试以创造模式破坏指定方块。
 *
 * 使用玩家眼睛位置到目标方块包围盒最近点的距离判断是否在 5 格交互范围内。
 * 条件满足时将目标方块设为空气，并通知该区块除 `a_Source` 外的订阅者。
 * `a_Source` 通常由发起操作的连接传入，由它自行回复操作结果，从而避免
 * 同一次操作被重复下发。
 *
 * @param a_World 方块所在的世界。
 * @param a_Pose 发起操作玩家的位置和姿态。
 * @param a_Position 要破坏的世界方块坐标。
 * @param a_Source 发起破坏操作的订阅者，可为空。
 * @return 目标在 5 格交互范围内且 Y 坐标属于世界高度时返回 true；
 *         目标原本是空气也视为成功。超出交互范围或坐标无效时返回 false。
 */
[[nodiscard]] bool TryBreakBlockInCreative(World&                         a_World,
                                           const PlayerPose&              a_Pose,
                                           BlockPosition                  a_Position,
                                           const BlockUpdateSubscription* a_Source = nullptr);

/**
 * @brief 尝试以创造模式在点击表面的外侧放置手持物品对应的方块。
 *
 * 放置成功需要同时满足：
 *
 * - 当前手持物品是已支持的普通方块；
 *
 * - 玩家能够够到被点击的支撑方块；
 *
 * - 目标方块不会与玩家碰撞箱相交；
 *
 * - 目标坐标在世界高度范围内且当前为空气；
 *
 * - 被点击的支撑方块非空气。
 *
 * 写入由 `World::TryPlaceBlock` 在同一次加锁中完成，并通知目标区块除
 * `a_Source` 外的订阅者。调用方应保证 `a_Target` 与点击表面相邻。
 *
 * @param a_World 方块所在的世界。
 * @param a_Pose 发起操作玩家的位置和姿态。
 * @param a_Clicked 玩家点击的支撑方块坐标。
 * @param a_Target 新方块的目标坐标。
 * @param a_Item 当前手持物品。
 * @param a_Source 发起放置操作的订阅者，可为空。
 * @return 所有放置条件均满足且写入成功时返回 true，否则返回 false。
 */
[[nodiscard]] bool TryPlaceBlockInCreative(World&                         a_World,
                                           const PlayerPose&              a_Pose,
                                           BlockPosition                  a_Clicked,
                                           BlockPosition                  a_Target,
                                           HotbarItem                     a_Item,
                                           const BlockUpdateSubscription* a_Source = nullptr);

}  // namespace BlockInteraction
