#pragma once

#include <cstdint>
#include <vector>

struct ChunkData;

namespace Protocol774 {
// Builds the Chunk Data and Light packet payload, including the packet ID.
std::vector<std::uint8_t> SerializeChunk(const ChunkData& a_Chunk);
}
