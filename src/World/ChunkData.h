#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

struct ChunkCoordinates {
    std::int32_t X;
    std::int32_t Z;

    bool operator==(const ChunkCoordinates&) const = default;
};

enum class BlockType : std::uint8_t {
    Air,
    GrassBlock,
    Dirt,
};

enum class Biome : std::uint8_t {
    Plains,
};

struct ChunkData {
    static constexpr std::size_t  SectionSize      = 16;  // 区块垂直长度
    static constexpr std::size_t  ColumnCount      = SectionSize * SectionSize;
    static constexpr std::size_t  BlocksPerSection = ColumnCount * SectionSize;
    static constexpr std::size_t  SectionCount     = 24;
    static constexpr std::int32_t MinY             = -64;
    static constexpr std::size_t  Height           = SectionCount * SectionSize;

    using Heightmap = std::array<std::uint16_t, ColumnCount>;

    ChunkCoordinates                            m_Coordinates;
    // X varies fastest, then Z, then Y starting at MinY.
    std::array<BlockType, Height * ColumnCount> m_Blocks{};
    Biome                                       m_UniformBiome  = Biome::Plains;
    std::uint8_t                                m_SkyLightLevel = 15;  // Uniform sky light level in [0, 15].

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
};
