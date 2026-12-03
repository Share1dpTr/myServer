#include "World.h"

#include "BlockUpdateSubscription.h"
#include "FlatWorld.h"

#include <cassert>
#include <iostream>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

ChunkData& World::GetOrGenerateChunk(ChunkCoordinates a_Coordinates) {
    const auto Existing = m_Chunks.find(a_Coordinates);
    if (Existing != m_Chunks.end()) { return Existing->second; }

    auto Chunk = FlatWorld::GenerateChunk(a_Coordinates);
    if (m_Storage != std::nullopt) { m_Storage->Apply(Chunk); }
    return m_Chunks.emplace(a_Coordinates, std::move(Chunk)).first->second;
}

ChunkData World::GetChunkSnapshot(ChunkCoordinates a_Coordinates, BlockUpdateSubscription* a_Subscriber) {
    const std::lock_guard Lock(m_Mutex);
    if (a_Subscriber != nullptr) {
        assert(&a_Subscriber->m_World == this);
        if (a_Subscriber->m_Chunks.insert(a_Coordinates).second) { m_BlockUpdateSubscribers[a_Coordinates].insert(a_Subscriber); }
    }
    return GetOrGenerateChunk(a_Coordinates);
}

std::optional<BlockType> World::GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z) {
    if (!ChunkData::IsValidY(a_Y)) { return std::nullopt; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    const std::lock_guard Lock(m_Mutex);
    return GetOrGenerateChunk({X.Chunk, Z.Chunk}).GetBlock(X.Local, a_Y, Z.Local);
}

bool World::SetBlock(BlockPosition a_Target, BlockType a_Block, const BlockUpdateSubscription* a_Source) {
    return SetBlockImpl(a_Target, a_Block, a_Source, std::nullopt);
}

bool World::TryPlaceBlock(BlockPosition a_Clicked, BlockPosition a_Target, BlockType a_Block, const BlockUpdateSubscription* a_Source) {
    return (a_Block != BlockType::Air) && SetBlockImpl(a_Target, a_Block, a_Source, a_Clicked);
}

bool World::SetBlockImpl(BlockPosition                  a_Position,
                         BlockType                      a_Block,
                         const BlockUpdateSubscription* a_Source,
                         std::optional<BlockPosition>   a_Support) {
    if (!ChunkData::IsValidY(a_Position.Y)) { return false; }

    const auto X = SplitBlockCoordinate(a_Position.X);
    const auto Z = SplitBlockCoordinate(a_Position.Z);

    const ChunkCoordinates Coordinates{X.Chunk, Z.Chunk};
    std::unique_lock       Lock(m_Mutex);
    auto&                  Chunk   = GetOrGenerateChunk(Coordinates);
    const auto             Current = Chunk.GetBlock(X.Local, a_Position.Y, Z.Local);

    if (a_Support != std::nullopt) {
        if ((Current != BlockType::Air) || !ChunkData::IsValidY(a_Support->Y)) { return false; }

        const auto  SupportX = SplitBlockCoordinate(a_Support->X);
        const auto  SupportZ = SplitBlockCoordinate(a_Support->Z);
        const auto& Support  = GetOrGenerateChunk({SupportX.Chunk, SupportZ.Chunk});

        if (Support.GetBlock(SupportX.Local, a_Support->Y, SupportZ.Local) == BlockType::Air) { return false; }
    }
    if (Current == a_Block) { return true; }
    if (m_Storage) {
        try {
            m_Storage->SaveBlock(Coordinates, X.Local, a_Position.Y, Z.Local, a_Block);
        } catch (const std::system_error& Error) {
            std::cerr << "Could not save chunk (" << Coordinates.X << ", " << Coordinates.Z << "): " << Error.what() << '\n';
            return false;
        }
    }
    Chunk.SetBlock(X.Local, a_Position.Y, Z.Local, a_Block);

    // 通知所有这个区块的订阅者方块已经修改
    const auto Subscribers = m_BlockUpdateSubscribers.find(Coordinates);

    if (Subscribers == m_BlockUpdateSubscribers.end()) { return true; }

    std::vector<std::shared_ptr<BlockUpdateSubscription::Wakeup>> Wakeups;

    for (auto* Subscriber : Subscribers->second) {
        if (Subscriber == a_Source) { continue; }
        if (auto Wakeup = Subscriber->Enqueue({a_Position, Coordinates})) { Wakeups.push_back(std::move(Wakeup)); }
    }
    Lock.unlock();
    for (const auto& Wakeup : Wakeups) { Wakeup->Notify(); }
    return true;
}

void World::RemoveBlockUpdateSubscriber(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber) {
    const auto Subscribers = m_BlockUpdateSubscribers.find(a_Chunk);
    assert(Subscribers != m_BlockUpdateSubscribers.end());
    Subscribers->second.erase(&a_Subscriber);

    // 只移除订阅记录，区块数据保留在内存中。
    if (Subscribers->second.empty()) { m_BlockUpdateSubscribers.erase(Subscribers); }
}
