#pragma once

#include "ChunkData.h"

namespace FlatWorld {
inline constexpr ChunkCoordinates SpawnChunk{0, 0};
inline constexpr auto             SpawnX = SpawnChunk.X * static_cast<std::int32_t>(ChunkData::SectionSize);
inline constexpr std::int32_t     SpawnY = 64;
inline constexpr auto             SpawnZ = SpawnChunk.Z * static_cast<std::int32_t>(ChunkData::SectionSize);

//! 这次测试代码是在中心区块生成临时的测试区块
ChunkData GenerateChunk(ChunkCoordinates a_Coordinates);
}  // namespace FlatWorld
