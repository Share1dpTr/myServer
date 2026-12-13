#pragma once

#include "BlockType.h"
#include "ChunkCoordinates.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

enum class Biome : std::uint8_t {
    Plains,
};

struct ChunkData {
    static constexpr std::size_t  SectionSize      = ChunkCoordinates::Width;  // 区块段每条边的方块数。
    static constexpr std::size_t  ColumnCount      = SectionSize * SectionSize;
    static constexpr std::size_t  BlocksPerSection = ColumnCount * SectionSize;
    static constexpr std::size_t  SectionCount     = 24;
    static constexpr std::int32_t MinY             = -64;
    static constexpr std::size_t  Height           = SectionCount * SectionSize;

    using Heightmap = std::array<std::uint16_t, ColumnCount>;

    struct BlockEdit {
        std::int32_t LocalX;
        std::int32_t Y;  // 世界坐标
        std::int32_t LocalZ;
        BlockType    Block;
    };

    explicit ChunkData(ChunkCoordinates a_Coordinates) : m_Coordinates(a_Coordinates) {}

    ChunkCoordinates m_Coordinates;
    std::uint64_t    m_Revision      = 0;  // 世界分配的快照版本，0 表示尚未发布
    Biome            m_UniformBiome  = Biome::Plains;
    std::uint8_t     m_SkyLightLevel = 15;  // Uniform sky light level in [0, 15].

    /** @brief 判断世界 Y 坐标是否位于区块的高度范围内。 */
    static constexpr bool IsValidY(std::int32_t a_Y) {
        return (a_Y >= MinY) && (a_Y < MinY + static_cast<std::int32_t>(Height));
    }

    /**
     * @brief 读取区块内的方块，X 和 Z 为区块内坐标，Y 为世界坐标。
     * @pre X 和 Z 在 [0, SectionSize) 内，Y 必须通过 IsValidY 检查。
     */
    BlockType GetBlock(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) const;

    /**
     * @brief 写入区块内的方块，X 和 Z 为区块内坐标，Y 为世界坐标。
     * @pre X 和 Z 在 [0, SectionSize) 内，Y 必须通过 IsValidY 检查。
     */
    void SetBlock(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ, BlockType a_Block);

    /**
     * @brief 将指定世界 Y 坐标上的整层方块设为同一类型。
     * @pre Y 必须通过 IsValidY 检查。
     */
    void FillLayer(std::int32_t a_Y, BlockType a_Block);

    /**
     * @brief 获取指定区块段的只读方块视图，无需复制方块数据。
     * @param[in] a_Index 区块段索引，从最低段（起始 Y 为 MinY）向上从 0 开始编号。
     * @pre a_Index 必须小于 SectionCount。
     * @return 包含 BlocksPerSection 个方块的视图，使用期间当前 ChunkData 对象必须存活。
     */
    std::span<const BlockType, BlocksPerSection> GetSection(std::size_t a_Index) const {
        return std::span<const BlockType, BlocksPerSection>(m_Blocks.data() + a_Index * BlocksPerSection, BlocksPerSection);
    }

    // Each value measures the height above MinY, with zero for an empty column.
    Heightmap GetSurfaceHeights() const;

   private:
    static std::size_t BlockIndex(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ);

    // X 变化最快，其次是 Z，最后是从 MinY 开始的 Y。
    std::array<BlockType, Height * ColumnCount> m_Blocks{};
};
