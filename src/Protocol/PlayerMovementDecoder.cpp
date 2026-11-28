#include "PlayerMovementDecoder.h"

#include <bit>
#include <cmath>
#include <cstddef>

namespace {

constexpr double       MaxHorizontalPosition   = 30'000'000.0;
constexpr std::uint8_t OnGroundFlag            = 0x01;
constexpr std::uint8_t HorizontalCollisionFlag = 0x02;

template <typename Float, typename UInt>
Float ReadFloat(std::span<const std::uint8_t>& a_Input) {
    UInt Bits = 0;
    for (const auto Byte : a_Input.first(sizeof(UInt))) { Bits = (Bits << 8) | Byte; }
    a_Input = a_Input.subspan(sizeof(UInt));
    return std::bit_cast<Float>(Bits);
}

}  // namespace

namespace Protocol774 {

std::optional<PlayerPose> DecodePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, PlayerPose a_Pose) {
    if ((a_PacketId < ServerboundMovePlayerPosition) || (a_PacketId > ServerboundMovePlayerStatusOnly)) { return std::nullopt; }

    const bool        HasPosition  = (a_PacketId == ServerboundMovePlayerPosition) || (a_PacketId == ServerboundMovePlayerPositionLook);
    const bool        HasLook      = (a_PacketId == ServerboundMovePlayerPositionLook) || (a_PacketId == ServerboundMovePlayerLook);
    const std::size_t ExpectedSize = (HasPosition ? 3 * sizeof(std::uint64_t) : 0) + (HasLook ? 2 * sizeof(std::uint32_t) : 0) + 1;
    if (a_Payload.size() != ExpectedSize) { return std::nullopt; }

    if (HasPosition) {
        a_Pose.X = ReadFloat<double, std::uint64_t>(a_Payload);
        a_Pose.Y = ReadFloat<double, std::uint64_t>(a_Payload);
        a_Pose.Z = ReadFloat<double, std::uint64_t>(a_Payload);
        if (!std::isfinite(a_Pose.X) || !std::isfinite(a_Pose.Y) || !std::isfinite(a_Pose.Z) ||
            (std::abs(a_Pose.X) > MaxHorizontalPosition) || (std::abs(a_Pose.Z) > MaxHorizontalPosition)) {
            return std::nullopt;
        }
    }

    if (HasLook) {
        a_Pose.Yaw   = ReadFloat<float, std::uint32_t>(a_Payload);
        a_Pose.Pitch = ReadFloat<float, std::uint32_t>(a_Payload);
        if (!std::isfinite(a_Pose.Yaw) || !std::isfinite(a_Pose.Pitch)) { return std::nullopt; }
    }

    const auto Flags = a_Payload.front();
    a_Pose.OnGround            = (Flags & OnGroundFlag) != 0;
    a_Pose.HorizontalCollision = (Flags & HorizontalCollisionFlag) != 0;
    return a_Pose;
}

}  // namespace Protocol774
