#pragma once

#include "ChunkData.h"

namespace FlatWorld {
inline constexpr ChunkCoordinates SpawnChunk{0, 0};
inline constexpr auto             SpawnX = SpawnChunk.X * ChunkCoordinates::Width;
inline constexpr std::int32_t     SpawnY = 64;
inline constexpr auto             SpawnZ = SpawnChunk.Z * ChunkCoordinates::Width;

// 直接填充新建的空区块，避免搬运整块方块数组。
void FillTerrain(ChunkData& a_Chunk);
}  // namespace FlatWorld
