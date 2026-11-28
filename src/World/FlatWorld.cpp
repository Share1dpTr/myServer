#include "FlatWorld.h"

ChunkData FlatWorld::GenerateChunk(ChunkCoordinates a_Coordinates) {
    ChunkData Chunk{a_Coordinates};

    constexpr auto DirtLayers = 2;
    constexpr auto GrassY     = SpawnY - 1;

    for (auto Y = GrassY - DirtLayers; Y < GrassY; ++Y) { Chunk.FillLayer(Y, BlockType::Dirt); }
    Chunk.FillLayer(GrassY, BlockType::GrassBlock);

    return Chunk;
}
