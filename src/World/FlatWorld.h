#pragma once

#include "ChunkData.h"

namespace FlatWorld {
inline constexpr ChunkCoordinates SpawnChunk{0, 0};
inline constexpr auto             SpawnX = SpawnChunk.X * ChunkCoordinates::Width;
inline constexpr std::int32_t     SpawnY = 64;
inline constexpr auto             SpawnZ = SpawnChunk.Z * ChunkCoordinates::Width;

ChunkData GenerateChunk(ChunkCoordinates a_Coordinates);
}  // namespace FlatWorld
