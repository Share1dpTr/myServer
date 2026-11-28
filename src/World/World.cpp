#include "World.h"

#include "FlatWorld.h"

#include <functional>

namespace {

constexpr auto MaxYExclusive = ChunkData::MinY + static_cast<std::int32_t>(ChunkData::Height);

bool IsValidY(std::int32_t a_Y) {
    return (a_Y >= ChunkData::MinY) && (a_Y < MaxYExclusive);
}

std::size_t BlockIndex(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) {
    return static_cast<std::size_t>(a_Y - ChunkData::MinY) * ChunkData::ColumnCount + static_cast<std::size_t>(a_LocalZ) * ChunkData::SectionSize +
           static_cast<std::size_t>(a_LocalX);
}

}  // namespace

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
    if (!IsValidY(a_Y)) { return std::nullopt; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    const std::lock_guard Lock(m_Mutex);
    return GetOrGenerateChunk({X.Chunk, Z.Chunk}).m_Blocks[BlockIndex(X.Local, a_Y, Z.Local)];
}

bool World::SetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z, BlockType a_Block) {
    if (!IsValidY(a_Y)) { return false; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    const std::lock_guard Lock(m_Mutex);
    GetOrGenerateChunk({X.Chunk, Z.Chunk}).m_Blocks[BlockIndex(X.Local, a_Y, Z.Local)] = a_Block;
    return true;
}
