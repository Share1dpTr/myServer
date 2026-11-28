#include "ChunkData.h"

#include <algorithm>
#include <cassert>

std::size_t ChunkData::BlockIndex(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) {
    assert((a_LocalX >= 0) && (a_LocalX < ChunkCoordinates::Width));
    assert((a_LocalZ >= 0) && (a_LocalZ < ChunkCoordinates::Width));
    assert(IsValidY(a_Y));

    return static_cast<std::size_t>(a_Y - MinY) * ColumnCount + static_cast<std::size_t>(a_LocalZ) * SectionSize +
           static_cast<std::size_t>(a_LocalX);
}

BlockType ChunkData::GetBlock(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) const {
    return m_Blocks[BlockIndex(a_LocalX, a_Y, a_LocalZ)];
}

void ChunkData::SetBlock(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ, BlockType a_Block) {
    m_Blocks[BlockIndex(a_LocalX, a_Y, a_LocalZ)] = a_Block;
}

void ChunkData::FillLayer(std::int32_t a_Y, BlockType a_Block) {
    std::fill_n(m_Blocks.data() + BlockIndex(0, a_Y, 0), ColumnCount, a_Block);
}

ChunkData::Heightmap ChunkData::GetSurfaceHeights() const {
    Heightmap Heights{};
    for (std::size_t Column = 0; Column < ColumnCount; ++Column) {
        auto SurfaceHeight = Height;

        while ((SurfaceHeight > 0) && (m_Blocks[(SurfaceHeight - 1) * ColumnCount + Column] == BlockType::Air)) { --SurfaceHeight; }
        Heights[Column] = static_cast<std::uint16_t>(SurfaceHeight);
    }
    return Heights;
}
