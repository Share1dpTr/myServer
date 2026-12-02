#pragma once

#include "ChunkCoordinates.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>

/** @brief 世界中的整数方块坐标，以方块为单位。 */
struct BlockPosition {
    std::int32_t X;
    std::int32_t Y;
    std::int32_t Z;

    auto operator<=>(const BlockPosition&) const = default;
};

struct BlockPositionHash {
    std::size_t operator()(BlockPosition a_Position) const noexcept {
        // 直接使用方块的世界 X、Z，保留同一区块内各列的区别。
        const auto Horizontal = ChunkCoordinatesHash{}({a_Position.X, a_Position.Z});
        const auto Height     = std::hash<std::int32_t>{}(a_Position.Y);
        return Horizontal ^ (Height + 0x9e3779b9u + (Horizontal << 6) + (Horizontal >> 2));
    }
};

enum class BlockFace : std::uint8_t {
    Down,
    Up,
    North,
    South,
    West,
    East,
};
