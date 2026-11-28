#pragma once

#include <cstdint>

namespace Protocol774 {

struct BlockPosition {
    std::int32_t X;
    std::int32_t Y;
    std::int32_t Z;
};

/** @brief 按协议的 X(26)、Z(26)、Y(12) 位布局打包世界方块坐标。 */
constexpr std::uint64_t PackBlockPosition(BlockPosition a_Position) {
    return ((static_cast<std::uint64_t>(a_Position.X) & 0x3ffffff) << 38) | ((static_cast<std::uint64_t>(a_Position.Z) & 0x3ffffff) << 12) |
           (static_cast<std::uint64_t>(a_Position.Y) & 0xfff);
}

/** @brief 解包世界方块坐标，并恢复三个轴的有符号值。 */
constexpr BlockPosition UnpackBlockPosition(std::uint64_t a_Packed) {
    const auto DecodeSigned = [](std::uint64_t a_Value, unsigned a_Bits) {
        const auto Sign = std::uint64_t{1} << (a_Bits - 1);
        const auto Bits = a_Value & ((Sign << 1) - 1);
        return static_cast<std::int32_t>(Bits ^ Sign) - static_cast<std::int32_t>(Sign);
    };
    return {DecodeSigned(a_Packed >> 38, 26), DecodeSigned(a_Packed, 12), DecodeSigned(a_Packed >> 12, 26)};
}

}  // namespace Protocol774
