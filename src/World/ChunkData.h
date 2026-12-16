#pragma once

#include "BlockType.h"
#include "ChunkCoordinates.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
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

    /**
     * @brief 统一段只保存一个方块类型；混合段才分配 4096 个方块及类型计数。
     * 复制区块时共享混合段，首次写入只分离受影响的段。
     */
    class Section {
       public:
        Section() = default;
        Section(const Section& a_Other);
        Section& operator=(const Section& a_Other);

        [[nodiscard]] bool          IsUniform() const { return !m_Dense; }
        [[nodiscard]] BlockType     operator[](std::size_t a_Index) const;
        [[nodiscard]] std::uint16_t Count(BlockType a_Block) const;
        [[nodiscard]] std::uint16_t NonAirCount() const { return static_cast<std::uint16_t>(BlocksPerSection - Count(BlockType::Air)); }

        // 不展开统一段。返回的视图只在原区块存活且未修改时有效。
        [[nodiscard]] std::span<const BlockType> DenseBlocks() const;

       private:
        friend struct ChunkData;
        struct Dense;
        std::shared_ptr<Dense> m_Dense;                     // 密集存储模式，非nullptr表示有数据
        BlockType              m_Uniform = BlockType::Air;  // 统一段里唯一的方块类型

        std::shared_ptr<Dense> PrepareWrite() const;
        void                   EnsureWritable();
        void                   SetPrepared(std::size_t a_Index, BlockType a_Block);
        void                   Compact(BlockType a_Block);
    };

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
    static constexpr bool IsValidY(std::int32_t a_Y) { return (a_Y >= MinY) && (a_Y < MinY + static_cast<std::int32_t>(Height)); }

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
     * @return 区块段只读引用，统一段也可以用下标访问，无需展开数组。
     */
    const Section& GetSection(std::size_t a_Index) const { return m_Sections[a_Index]; }

    // 每列最高非空气方块上方一格相对于 MinY 的高度，空列为 0。
    const Heightmap& GetSurfaceHeights() const { return m_Heights; }

   private:
    friend class ChunkManager;

    // 只为需要展开或分离的段预留数组，存盘成功后才将其装入当前区块。
    using PreparedSections = std::array<std::shared_ptr<Section::Dense>, SectionCount>;

    [[nodiscard]] PreparedSections PrepareEdits(std::span<const BlockEdit> a_Edits) const;
    void                           ApplyEdits(std::span<const BlockEdit> a_Edits, PreparedSections&& a_Prepared);

    static std::size_t BlockIndex(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ);

    void                              WritePreparedBlock(std::size_t a_Index, BlockType a_Block);
    std::array<Section, SectionCount> m_Sections;
    Heightmap                         m_Heights{};
};
