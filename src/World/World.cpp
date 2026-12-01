#include "World.h"

#include "FlatWorld.h"

#include <sys/eventfd.h>
#include <unistd.h>
#include <algorithm>
#include <cassert>
#include <cerrno>

ChunkData& World::GetOrGenerateChunk(ChunkCoordinates a_Coordinates) {
    const auto Existing = m_Chunks.find(a_Coordinates);
    if (Existing != m_Chunks.end()) { return Existing->second; }

    return m_Chunks.emplace(a_Coordinates, FlatWorld::GenerateChunk(a_Coordinates)).first->second;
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
    const std::lock_guard  Lock(m_Mutex);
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
    Chunk.SetBlock(X.Local, a_Position.Y, Z.Local, a_Block);

    // 通知所有这个区块的订阅者方块已经修改
    const auto Subscribers = m_BlockUpdateSubscribers.find(Coordinates);
    if (Subscribers == m_BlockUpdateSubscribers.end()) { return true; }
    for (auto* Subscriber : Subscribers->second) {
        if (Subscriber != a_Source) { Subscriber->Enqueue({a_Position, Coordinates}); }
    }
    return true;
}

void World::RemoveBlockUpdateSubscriber(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber) {
    const auto Subscribers = m_BlockUpdateSubscribers.find(a_Chunk);
    assert(Subscribers != m_BlockUpdateSubscribers.end());
    Subscribers->second.erase(&a_Subscriber);
    if (Subscribers->second.empty()) { m_BlockUpdateSubscribers.erase(Subscribers); }  // 一个区块没有订阅者了就卸载
}

BlockUpdateSubscription::BlockUpdateSubscription(World& a_World) : m_World(a_World), m_WakeFd(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}

BlockUpdateSubscription::~BlockUpdateSubscription() {
    if (m_WakeFd < 0 /*fd调用失败*/) { return; }

    {
        const std::lock_guard Lock(m_World.m_Mutex);
        for (const auto Chunk : m_Chunks) { m_World.RemoveBlockUpdateSubscriber(Chunk, *this); }
    }
    close(m_WakeFd);
}

void BlockUpdateSubscription::ForgetChunks(std::span<const ChunkCoordinates> a_Chunks) {
    if (a_Chunks.empty()) { return; }

    const std::lock_guard Lock(m_World.m_Mutex);
    for (const auto Chunk : a_Chunks) {
        if (m_Chunks.erase(Chunk) != 0) { m_World.RemoveBlockUpdateSubscriber(Chunk, *this); }
    }
    std::erase_if(m_Pending, [&](const Update& a_Update) { return !m_Chunks.contains(a_Update.Chunk); });
}

void BlockUpdateSubscription::Enqueue(Update a_Update) {
    constexpr std::size_t MaxPendingUpdates = 4096;
    if (m_Pending.size() == MaxPendingUpdates) {
        m_Overflowed = true;
        return;
    }
    m_Pending.push_back(a_Update);
    if (m_HasPending.exchange(true)) { return; }  // 已经有待更新方块事件了，不需要重复唤醒订阅者

    // 唤醒订阅者的事件循环，通知有新的待更新方块事件
    while (eventfd_write(m_WakeFd, 1) < 0) {
        if (errno == EINTR) { continue; }
        break;  // 失败时不再尝试唤醒，订阅者会在下一次轮询时检查 m_HasPending
    }
}

bool BlockUpdateSubscription::TakePending(std::vector<Update>& a_Updates) {
    a_Updates.clear();
    if (!m_HasPending.load()) { return true; }

    const std::lock_guard Lock(m_World.m_Mutex);
    if (m_Overflowed) { return false; }

    eventfd_t Signal;
    while (eventfd_read(m_WakeFd, &Signal) < 0) {
        if (errno != EINTR) { return false; }
    }

    m_Pending.swap(a_Updates);
    m_HasPending.store(false);
    return true;
}
