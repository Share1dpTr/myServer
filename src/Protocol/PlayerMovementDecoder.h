#pragma once

#include "../World/PlayerPose.h"

#include <cstdint>
#include <optional>
#include <span>

namespace Protocol774 {

inline constexpr std::uint32_t ServerboundMovePlayerPosition     = 0x1d;
inline constexpr std::uint32_t ServerboundMovePlayerPositionLook = 0x1e;
inline constexpr std::uint32_t ServerboundMovePlayerLook         = 0x1f;
inline constexpr std::uint32_t ServerboundMovePlayerStatusOnly   = 0x20;

// 解码包 ID 之后的载荷，并保留该变体未携带的坐标或朝向。
std::optional<PlayerPose> DecodePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, PlayerPose a_Pose);

}  // namespace Protocol774
