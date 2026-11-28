#pragma once

#include "ChunkData.h"

namespace FlatWorld {
inline constexpr ChunkCoordinates SpawnChunk{0, 0};
inline constexpr auto             SpawnX = SpawnChunk.X * static_cast<std::int32_t>(ChunkData::SectionSize);
inline constexpr std::int32_t     SpawnY = 64;
inline constexpr auto             SpawnZ = SpawnChunk.Z * static_cast<std::int32_t>(ChunkData::SectionSize);

ChunkData GenerateChunk(ChunkCoordinates a_Coordinates);
}  // namespace FlatWorld
