#include "FlatWorld.h"

void FlatWorld::FillTerrain(ChunkData& a_Chunk) {
    constexpr auto DirtLayers = 2;
    constexpr auto GrassY     = SpawnY - 1;

    for (auto Y = GrassY - DirtLayers; Y < GrassY; ++Y) { a_Chunk.FillLayer(Y, BlockType::Dirt); }
    a_Chunk.FillLayer(GrassY, BlockType::GrassBlock);
}
