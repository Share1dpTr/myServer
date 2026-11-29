#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>

/** @brief 区块在世界中的水平坐标，以区块为单位。 */
struct ChunkCoordinates {
    static constexpr std::int32_t Width = 16;

    std::int32_t X;
    std::int32_t Z;

    bool operator==(const ChunkCoordinates&) const = default;

    // 逐轴运算。X 和 Z 的结果都必须在 std::int32_t 的表示范围内。
    constexpr ChunkCoordinates& operator+=(const ChunkCoordinates& a_Other) noexcept {
        X += a_Other.X;
        Z += a_Other.Z;
        return *this;
    }

    constexpr ChunkCoordinates& operator-=(const ChunkCoordinates& a_Other) noexcept {
        X -= a_Other.X;
        Z -= a_Other.Z;
        return *this;
    }

    [[nodiscard]] constexpr ChunkCoordinates operator+(const ChunkCoordinates& a_Other) const noexcept {
        auto Result = *this;
        Result += a_Other;
        return Result;
    }

    [[nodiscard]] constexpr ChunkCoordinates operator-(const ChunkCoordinates& a_Other) const noexcept {
        auto Result = *this;
        Result -= a_Other;
        return Result;
    }
};

struct ChunkCoordinatesHash {
    std::size_t operator()(ChunkCoordinates a_Coordinates) const noexcept {
        const auto X = static_cast<std::uint32_t>(a_Coordinates.X);
        const auto Z = static_cast<std::uint32_t>(a_Coordinates.Z);
        return std::hash<std::uint64_t>{}((static_cast<std::uint64_t>(X) << 32) | Z);
    }
};

/** @brief 世界方块坐标在单个水平轴上的区块位置。 */
struct ChunkAxisPosition {
    std::int32_t Chunk;  ///< 所在区块的坐标，以区块为单位。
    std::int32_t Local;  ///< 区块内的方块下标，范围为 [0, ChunkCoordinates::Width)。
};

/**
 * @brief 将单个水平轴的世界方块坐标拆为区块坐标和区块内下标。
 * @param[in] a_Block X 或 Z 轴的整数坐标，以方块为单位。
 * @return 向下取整得到的区块坐标，以及从该区块起点算起的方块下标。
 * @note 例如 -1 对应区块 -1、区块内下标 15，-16 对应区块 -1、区块内下标 0。
 */
constexpr ChunkAxisPosition SplitBlockCoordinate(std::int32_t a_Block) {
    const auto Chunk = a_Block / ChunkCoordinates::Width;
    const auto Local = a_Block % ChunkCoordinates::Width;
    if (Local < 0) { return {Chunk - 1, Local + ChunkCoordinates::Width}; }
    return {Chunk, Local};
}

/**
 * @brief 将世界中的水平位置换算为所在区块的坐标。
 * @param[in] a_X 世界 X 坐标，以方块为单位，可以带小数。
 * @param[in] a_Z 世界 Z 坐标，以方块为单位，可以带小数。
 * @pre 两个坐标都必须是有限值，且向下取整后的值能用 std::int32_t 表示。
 * @return 所在区块的 X 和 Z 坐标。例如世界位置 (-0.1, 16.0) 对应区块 (-1, 1)。
 */
inline ChunkCoordinates ChunkFromPosition(double a_X, double a_Z) {
    const auto BlockX = static_cast<std::int32_t>(std::floor(a_X));
    const auto BlockZ = static_cast<std::int32_t>(std::floor(a_Z));
    return {SplitBlockCoordinate(BlockX).Chunk, SplitBlockCoordinate(BlockZ).Chunk};
}
