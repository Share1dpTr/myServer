#pragma once

#include "../World/BlockPosition.h"

#include <cstdint>
#include <optional>
#include <span>

namespace Protocol774 {

inline constexpr std::uint32_t ServerboundPickItemFromBlock = 0x23;
inline constexpr std::uint32_t ServerboundPlayerAction = 0x28;
inline constexpr std::uint32_t ServerboundUseItemOn    = 0x3f;

enum class PlayerActionType : std::uint32_t {
    StartDestroyBlock   = 0,
    AbortDestroyBlock   = 1,
    StopDestroyBlock    = 2,
    DropAllItems        = 3,
    DropItem            = 4,
    ReleaseUseItem      = 5,
    SwapItemWithOffhand = 6,
    Stab                = 7,
};

/** @brief 客户端 Player Action 数据包解码后供 Play 阶段处理的动作信息。 */
struct PlayerAction {
    PlayerActionType Type;      // 动作类型，例如开始、取消或结束破坏方块。
    BlockPosition    Position;  // 包中携带的世界方块坐标，破坏动作以此定位目标方块。
    std::uint32_t    Sequence;  // 客户端发送的操作序号，服务端确认方块操作时原样回传。
};

/** @brief 解码 Player Action 的包体，字段缺失或无效时返回 std::nullopt。 */
std::optional<PlayerAction> DecodePlayerAction(std::span<const std::uint8_t> a_Payload);
std::optional<BlockPosition> DecodePickItemFromBlock(std::span<const std::uint8_t> a_Payload);

/** @brief 客户端 Use Item On 数据包解码后供 Play 阶段处理的方块交互信息。 */
struct UseItemOn {
    BlockPosition ClickedBlock;    // 被点击方块的世界坐标。
    BlockFace     Face;            // 被点击方块表面的方向，用于计算放置目标方块。
    std::uint32_t Sequence;        // 客户端的操作序号，服务端在方块操作确认包中原样回传。
    bool          OffHand;         // 是否由副手执行；true 表示副手，false 表示主手。
    bool          WorldBorderHit;  // 客户端是否报告此次交互命中世界边界墙。
};

std::optional<UseItemOn> DecodeUseItemOn(std::span<const std::uint8_t> a_Payload);

}  // namespace Protocol774
