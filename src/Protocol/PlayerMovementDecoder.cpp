#include "PlayerMovementDecoder.h"
#include "PacketDecoding.h"

#include <cmath>
#include <cstddef>

namespace {

constexpr double       MaxHorizontalPosition   = 30'000'000.0;
constexpr std::uint8_t OnGroundFlag            = 0x01;
constexpr std::uint8_t HorizontalCollisionFlag = 0x02;

}  // namespace

namespace Protocol774 {

std::optional<PlayerPose> DecodePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, PlayerPose a_Pose) {
    if ((a_PacketId < ServerboundMovePlayerPosition) || (a_PacketId > ServerboundMovePlayerStatusOnly)) { return std::nullopt; }

    const bool  HasPosition = (a_PacketId == ServerboundMovePlayerPosition) || (a_PacketId == ServerboundMovePlayerPositionLook);
    const bool  HasLook     = (a_PacketId == ServerboundMovePlayerPositionLook) || (a_PacketId == ServerboundMovePlayerLook);
    std::size_t Offset      = 0;

    if (HasPosition) {
        if (!PacketDecoding::ReadFloat64(a_Payload, Offset, a_Pose.X) || !PacketDecoding::ReadFloat64(a_Payload, Offset, a_Pose.Y) ||
            !PacketDecoding::ReadFloat64(a_Payload, Offset, a_Pose.Z) || !std::isfinite(a_Pose.X) || !std::isfinite(a_Pose.Y) ||
            !std::isfinite(a_Pose.Z) ||
            (std::abs(a_Pose.X) > MaxHorizontalPosition) || (std::abs(a_Pose.Z) > MaxHorizontalPosition)) {
            return std::nullopt;
        }
    }

    if (HasLook) {
        if (!PacketDecoding::ReadFloat32(a_Payload, Offset, a_Pose.Yaw) || !PacketDecoding::ReadFloat32(a_Payload, Offset, a_Pose.Pitch) ||
            !std::isfinite(a_Pose.Yaw) || !std::isfinite(a_Pose.Pitch)) {
            return std::nullopt;
        }
    }

    if (a_Payload.size() - Offset != 1) { return std::nullopt; }
    const auto Flags           = a_Payload[Offset];
    a_Pose.OnGround            = (Flags & OnGroundFlag) != 0;
    a_Pose.HorizontalCollision = (Flags & HorizontalCollisionFlag) != 0;
    return a_Pose;
}

}  // namespace Protocol774
