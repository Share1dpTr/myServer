#include "World.h"

#include "FlatWorld.h"

#include <functional>

std::size_t World::ChunkCoordinatesHash::operator()(ChunkCoordinates a_Coordinates) const noexcept {
    const auto X = static_cast<std::uint32_t>(a_Coordinates.X);
    const auto Z = static_cast<std::uint32_t>(a_Coordinates.Z);
    return std::hash<std::uint64_t>{}((static_cast<std::uint64_t>(X) << 32) | Z);
}

ChunkData& World::GetOrGenerateChunk(ChunkCoordinates a_Coordinates) {
    const auto Existing = m_Chunks.find(a_Coordinates);
    if (Existing != m_Chunks.end()) { return Existing->second; }

    return m_Chunks.emplace(a_Coordinates, FlatWorld::GenerateChunk(a_Coordinates)).first->second;
}

ChunkData World::GetChunkSnapshot(ChunkCoordinates a_Coordinates) {
    const std::lock_guard Lock(m_Mutex);
    return GetOrGenerateChunk(a_Coordinates);
}

std::optional<BlockType> World::GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z) {
    if (!ChunkData::IsValidY(a_Y)) { return std::nullopt; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    const std::lock_guard Lock(m_Mutex);
    return GetOrGenerateChunk({X.Chunk, Z.Chunk}).GetBlock(X.Local, a_Y, Z.Local);
}

bool World::SetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z, BlockType a_Block) {
    if (!ChunkData::IsValidY(a_Y)) { return false; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    const std::lock_guard Lock(m_Mutex);
    GetOrGenerateChunk({X.Chunk, Z.Chunk}).SetBlock(X.Local, a_Y, Z.Local, a_Block);
    return true;
}
