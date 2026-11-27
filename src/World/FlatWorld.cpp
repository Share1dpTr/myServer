#include "FlatWorld.h"

#include <algorithm>

ChunkData FlatWorld::GenerateChunk(ChunkCoordinates a_Coordinates) {
    ChunkData Chunk{a_Coordinates};
    if (a_Coordinates == SpawnChunk) {
        constexpr auto DirtLayers = 2;
        constexpr auto GrassLayer = SpawnY - 1 - ChunkData::MinY;
        const auto     GrassStart = Chunk.Blocks.begin() + GrassLayer * ChunkData::ColumnCount;

        std::fill_n(GrassStart - DirtLayers * ChunkData::ColumnCount, DirtLayers * ChunkData::ColumnCount, BlockType::Dirt);
        std::fill_n(GrassStart, ChunkData::ColumnCount, BlockType::GrassBlock);
    }
    return Chunk;
}
