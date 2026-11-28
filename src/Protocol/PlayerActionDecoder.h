#pragma once

#include "../World/BlockPosition.h"

#include <cstdint>
#include <optional>
#include <span>

namespace Protocol774 {

inline constexpr std::uint32_t ServerboundPlayerAction = 0x28;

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
    PlayerActionType Type;      ///< 动作类型，例如开始、取消或结束破坏方块。
    BlockPosition    Position;  ///< 包中携带的世界方块坐标，破坏动作以此定位目标方块。
    std::uint32_t    Sequence;  ///< 客户端发送的操作序号，服务端确认方块操作时原样回传。
};

/** @brief 解码 Player Action 的包体，字段缺失或无效时返回 std::nullopt。 */
std::optional<PlayerAction> DecodePlayerAction(std::span<const std::uint8_t> a_Payload);

}  // namespace Protocol774
