#include "World/World.h"

#include <iostream>
#include <limits>

int main() {
    World WorldUnderTest;

    // 世界坐标 (-1, 63, -17) 位于区块 (-1, -2) 的本地列 (15, 15)。
    constexpr ChunkCoordinates Coordinates{-1, -2};
    constexpr auto BlockIndex = (63 - ChunkData::MinY) * ChunkData::ColumnCount + 15 * ChunkData::SectionSize + 15;

    const auto Before = WorldUnderTest.GetChunkSnapshot(Coordinates);
    if ((Before.m_Coordinates != Coordinates) || (Before.m_Blocks[BlockIndex] != BlockType::GrassBlock) ||
        (WorldUnderTest.GetBlock(-1, 62, -17) != BlockType::Dirt) || (WorldUnderTest.GetBlock(-1, 64, -17) != BlockType::Air)) {
        std::cerr << "Unexpected flat terrain at negative coordinates\n";
        return 1;
    }

    if (!WorldUnderTest.SetBlock(-1, 63, -17, BlockType::Air) || (WorldUnderTest.GetBlock(-1, 63, -17) != BlockType::Air) ||
        (WorldUnderTest.GetBlock(-2, 63, -17) != BlockType::GrassBlock) || (WorldUnderTest.GetBlock(-1, 63, -16) != BlockType::GrassBlock)) {
        std::cerr << "Block write did not stay at the requested position\n";
        return 1;
    }

    const auto After = WorldUnderTest.GetChunkSnapshot(Coordinates);
    if ((After.m_Blocks[BlockIndex] != BlockType::Air) || (Before.m_Blocks[BlockIndex] != BlockType::GrassBlock)) {
        std::cerr << "Chunk snapshots did not preserve their captured state\n";
        return 1;
    }

    constexpr auto LowestY  = ChunkData::MinY;
    constexpr auto HighestY = LowestY + static_cast<std::int32_t>(ChunkData::Height) - 1;
    if (!WorldUnderTest.SetBlock(-1, LowestY, -17, BlockType::Dirt) || !WorldUnderTest.SetBlock(-1, HighestY, -17, BlockType::Dirt) ||
        (WorldUnderTest.GetBlock(-1, LowestY, -17) != BlockType::Dirt) || (WorldUnderTest.GetBlock(-1, HighestY, -17) != BlockType::Dirt) ||
        WorldUnderTest.GetBlock(-1, std::numeric_limits<std::int32_t>::min(), -17).has_value() ||
        WorldUnderTest.SetBlock(-1, HighestY + 1, -17, BlockType::Dirt)) {
        std::cerr << "Unexpected behavior at the world height limits\n";
        return 1;
    }
}
