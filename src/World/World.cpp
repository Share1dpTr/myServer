#include "World.h"

#include "FlatWorld.h"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <system_error>
#include <utility>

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

BlockUpdateSubscription::BlockUpdateSubscription(World& a_World, std::shared_ptr<Wakeup> a_Wakeup)
    : m_World(a_World), m_Wakeup(std::move(a_Wakeup)) {}

BlockUpdateSubscription::~BlockUpdateSubscription() {
    const std::lock_guard Lock(m_World.m_Mutex);
    for (const auto Chunk : m_Chunks) { m_World.RemoveBlockUpdateSubscriber(Chunk, *this); }
}

void BlockUpdateSubscription::ForgetChunks(std::span<const ChunkCoordinates> a_Chunks) {
    if (a_Chunks.empty()) { return; }

    const std::lock_guard Lock(m_World.m_Mutex);
    for (const auto Chunk : a_Chunks) {
        if (m_Chunks.erase(Chunk) != 0) { m_World.RemoveBlockUpdateSubscriber(Chunk, *this); }
    }
    std::erase_if(m_Pending, [&](const Update& a_Update) {
        if (m_Chunks.contains(a_Update.Chunk)) { return false; }
        m_PendingPositions.erase(a_Update.Position);
        return true;
    });
    if (m_Pending.empty() && !m_Overflowed) { m_HasPending.store(false); }
}

std::shared_ptr<BlockUpdateSubscription::Wakeup> BlockUpdateSubscription::Enqueue(Update a_Update) {
    constexpr std::size_t MaxPendingUpdates = 4096;
    if (m_Pending.size() == MaxPendingUpdates) {
        if (!m_PendingPositions.contains(a_Update.Position)) { m_Overflowed = true; }
        return nullptr;
    }
    const auto [Entry, Inserted] = m_PendingPositions.insert(a_Update.Position);
    if (!Inserted) { return nullptr; }  // 已经有相同位置的待更新方块事件，直接返回 nullptr。
    try {
        m_Pending.push_back(a_Update);
    } catch (...) {
        m_PendingPositions.erase(Entry);
        throw;
    }
    if (m_HasPending.exchange(true)) { return nullptr; }  // 已经有待发送的方块事件，直接返回 nullptr，保证在有数据时只唤醒一次。
    return m_Wakeup;
}

bool BlockUpdateSubscription::TakePending(std::vector<Update>& a_Updates) {
    a_Updates.clear();
    if (!m_HasPending.load()) { return true; }

    // m_Wakeup 的清空Consume() 放在PlaySession::RunPlayLoop()的末尾了，提前唤醒

    const std::lock_guard Lock(m_World.m_Mutex);
    if (m_Overflowed) { return false; }

    m_Pending.swap(a_Updates);
    m_PendingPositions.clear();
    m_HasPending.store(false);
    return true;
}
