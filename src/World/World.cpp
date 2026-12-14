#include "World.h"

#include "BlockUpdateSubscription.h"
#include "FlatWorld.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace {
// TODO: 原版客户端是按照重力下落ticks计数逐渐加快的算法，这里暂时先使用简化版本
constexpr std::uint64_t SandStepTicks         = 4;    // 沙子下落一格的ticks
constexpr std::uint64_t ChunkEvictionInterval = 20;   // 每轮区块回收间隔的ticks
constexpr std::uint64_t ChunkIdleTicks        = 600;  // 区块回收前等待的ticks
}  // namespace

void World::Tick() {
    constexpr std::size_t MaxSandChecksPerTick = 32;
    Wakeups               PendingWakeups;
    {
        const std::lock_guard                           Lock(m_Mutex);
        const auto                                      Tick = m_AgeInTicks.fetch_add(1, std::memory_order_relaxed) + 1;
        std::array<BlockPosition, MaxSandChecksPerTick> Positions;
        std::size_t                                     Count = 0;
        while (Count < Positions.size() && !m_SandChecks.empty() && m_SandChecks.front().DueTick <= Tick) {
            const auto Position = m_SandChecks.front().Position;
            Positions[Count++]  = Position;
            m_SandChecks.pop_front();
            m_QueuedSandChecks.erase(Position);
        }

        // 同列从下往上处理，防止刚落到下一格的沙子在本刻再被处理一次。
        const auto Batch = std::span(Positions).first(Count);
        std::ranges::sort(Batch);
        for (const auto Position : Batch) {
            const auto X     = SplitBlockCoordinate(Position.X);
            const auto Z     = SplitBlockCoordinate(Position.Z);
            auto&      Chunk = m_Chunks.at({X.Chunk, Z.Chunk});
            const auto Below = Position.Y - 1;
            if (Chunk.Data->GetBlock(X.Local, Position.Y, Z.Local) != BlockType::Sand ||
                Chunk.Data->GetBlock(X.Local, Below, Z.Local) != BlockType::Air) {
                continue;
            }

            const std::array Edits{ChunkData::BlockEdit{X.Local, Position.Y, Z.Local, BlockType::Air},
                                   ChunkData::BlockEdit{X.Local, Below, Z.Local, BlockType::Sand}};
            if (!CommitBlockEdits(Chunk, Edits, nullptr, PendingWakeups)) { QueueSandCheck({X.Chunk, Z.Chunk}, X.Local, Position.Y, Z.Local); }
        }
        if (Tick % ChunkEvictionInterval == 0) { EvictIdleChunks(Tick); }
    }
    for (const auto& Wakeup : PendingWakeups) { Wakeup->Notify(); }
}

std::uint64_t World::AgeInTicks() const noexcept {
    return m_AgeInTicks.load(std::memory_order_relaxed);
}

std::size_t World::LoadedChunkCount() const {
    const std::lock_guard Lock(m_Mutex);
    return m_Chunks.size();
}

// TODO:把暂时没人修改过的区块从服务端内存里移除，这一版先删除
void World::EvictIdleChunks(std::uint64_t a_Tick) {
    std::unordered_set<ChunkCoordinates, ChunkCoordinatesHash> ChunksWithSandChecks;
    for (const auto& Check : m_SandChecks) {
        ChunksWithSandChecks.insert({SplitBlockCoordinate(Check.Position.X).Chunk, SplitBlockCoordinate(Check.Position.Z).Chunk});
    }

    // 删除区块需要满足 空闲600ticks，没有修改过区块， 没有订阅者，没有待处理沙子等特殊方块
    std::erase_if(m_Chunks, [&](const auto& Entry) {
        const auto& [Coordinates, Chunk] = Entry;
        return a_Tick - Chunk.LastUsedTick >= ChunkIdleTicks && !Chunk.HasUnsavedEdits && !m_BlockUpdateSubscribers.contains(Coordinates) &&
               !ChunksWithSandChecks.contains(Coordinates);
    });
}

World::CachedChunk& World::GetOrGenerateChunk(ChunkCoordinates a_Coordinates) {
    const auto Existing = m_Chunks.find(a_Coordinates);
    if (Existing != m_Chunks.end()) {
        Existing->second.LastUsedTick = AgeInTicks();
        return Existing->second;
    }

    auto Chunk = std::make_shared<ChunkData>(a_Coordinates);
    FlatWorld::FillTerrain(*Chunk);
    if (m_Storage != std::nullopt) {
        m_Storage->Apply(*Chunk, [&](const ChunkData::BlockEdit& Edit) {
            // 存档里尚未落稳的沙子，在区块加载后继续下落。
            if (Edit.Block == BlockType::Sand) { QueueSandCheck(a_Coordinates, Edit.LocalX, Edit.Y, Edit.LocalZ); }
        });
    }
    // 更新区块后修改版本号，旧缓存失效
    Chunk->m_Revision = m_NextChunkRevision++;
    return m_Chunks.emplace(a_Coordinates, CachedChunk{std::move(Chunk), AgeInTicks()}).first->second;
}

World::ChunkSnapshot World::GetChunkSnapshot(ChunkCoordinates a_Coordinates, BlockUpdateSubscription* a_Subscriber) {
    const std::lock_guard Lock(m_Mutex);
    auto&                 Chunk = GetOrGenerateChunk(a_Coordinates);
    if (a_Subscriber != nullptr) {
        assert(&a_Subscriber->m_World == this);
        if (a_Subscriber->m_Chunks.insert(a_Coordinates).second) { m_BlockUpdateSubscribers[a_Coordinates].insert(a_Subscriber); }
    }
    Chunk.Published = true;
    return Chunk.Data;
}

std::optional<BlockType> World::GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z) {
    if (!ChunkData::IsValidY(a_Y)) { return std::nullopt; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    const std::lock_guard Lock(m_Mutex);
    return GetOrGenerateChunk({X.Chunk, Z.Chunk}).Data->GetBlock(X.Local, a_Y, Z.Local);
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
    const auto             Current = Chunk.Data->GetBlock(X.Local, a_Position.Y, Z.Local);

    if (a_Support != std::nullopt) {
        if ((Current != BlockType::Air) || !ChunkData::IsValidY(a_Support->Y)) { return false; }

        const auto  SupportX = SplitBlockCoordinate(a_Support->X);
        const auto  SupportZ = SplitBlockCoordinate(a_Support->Z);
        const auto& Support  = GetOrGenerateChunk({SupportX.Chunk, SupportZ.Chunk});

        if (Support.Data->GetBlock(SupportX.Local, a_Support->Y, SupportZ.Local) == BlockType::Air) { return false; }
    }
    if (Current == a_Block) { return true; }

    const ChunkData::BlockEdit Edit{X.Local, a_Position.Y, Z.Local, a_Block};
    Wakeups                    PendingWakeups;
    if (!CommitBlockEdits(Chunk, std::span(&Edit, 1), a_Source, PendingWakeups)) { return false; }
    Lock.unlock();
    for (const auto& Wakeup : PendingWakeups) { Wakeup->Notify(); }
    return true;
}

bool World::CommitBlockEdits(CachedChunk&                          a_Chunk,
                             std::span<const ChunkData::BlockEdit> a_Edits,
                             const BlockUpdateSubscription*        a_Source,
                             Wakeups&                              a_Wakeups) {
    // Chunk 粒度的 COW 写时复制
    // 网络线程调用 GetChunkSnapshot() 在获取区块时将 Published 置为true。为避免数据竞争需要复制一份区块
    // Copy 是一个指向复制副本的新指针

    const auto Coordinates = a_Chunk.Data->m_Coordinates;
    auto       Copy        = a_Chunk.Published ? std::make_shared<ChunkData>(*a_Chunk.Data) : nullptr;
    auto&      Data        = Copy == nullptr ? *a_Chunk.Data : *Copy;

    auto Prepared = Data.PrepareEdits(a_Edits);

    //? 为什么要拆成 PrepareEdits() 和 ApplyEdits() ?
    //* 中间隔了一个写磁盘的操作，需要考虑写磁盘失败的情况和 PrepareEdits() 创建副本失败的情况

    if (m_Storage != std::nullopt) {
        try {
            m_Storage->SaveBlocks(Coordinates, a_Edits);
        } catch (const std::system_error& Error) {
            std::cerr << "Could not save chunk (" << Coordinates.X << ", " << Coordinates.Z << "): " << Error.what() << '\n';
            return false;
        }
    } else {
        a_Chunk.HasUnsavedEdits = true;  // 修改过的区块就不能删除了
    }

    Data.ApplyEdits(a_Edits, std::move(Prepared));
    Data.m_Revision = m_NextChunkRevision++;
    if (Copy != nullptr) {
        // 这里让指针指向新的副本，旧的指针在网络线程调用执行完就自动销毁了
        a_Chunk.Data      = std::move(Copy);
        a_Chunk.Published = false;
    }

    const auto Subscribers = m_BlockUpdateSubscribers.find(Coordinates);
    for (const auto& Edit : a_Edits) {
        const auto Above = Edit.Y + 1;

        // 处理沙子的逻辑是，某一格变成沙子就处理沙子，某一格变成空气就检查上方是不是沙子
        if (Edit.Block == BlockType::Sand) { QueueSandCheck(Coordinates, Edit.LocalX, Edit.Y, Edit.LocalZ); }
        if (Edit.Block == BlockType::Air && ChunkData::IsValidY(Above) && Data.GetBlock(Edit.LocalX, Above, Edit.LocalZ) == BlockType::Sand) {
            QueueSandCheck(Coordinates, Edit.LocalX, Above, Edit.LocalZ);
        }

        // 通知订阅者
        if (Subscribers == m_BlockUpdateSubscribers.end()) { continue; }
        const BlockPosition Position{Coordinates.X * ChunkCoordinates::Width + Edit.LocalX, Edit.Y,
                                     Coordinates.Z * ChunkCoordinates::Width + Edit.LocalZ};
        for (auto* Subscriber : Subscribers->second) {
            if (Subscriber == a_Source) { continue; }
            if (auto Wakeup = Subscriber->Enqueue({Position, Coordinates})) { a_Wakeups.push_back(std::move(Wakeup)); }
        }
    }
    return true;
}

void World::QueueSandCheck(ChunkCoordinates a_Chunk, std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) {
    if (a_Y == ChunkData::MinY) { return; }  // 沙子掉到虚空后直接消除
    const auto X = static_cast<std::int64_t>(a_Chunk.X) * ChunkCoordinates::Width + a_LocalX;
    const auto Z = static_cast<std::int64_t>(a_Chunk.Z) * ChunkCoordinates::Width + a_LocalZ;
    if (!std::in_range<std::int32_t>(X) || !std::in_range<std::int32_t>(Z)) { return; }

    const BlockPosition Position{static_cast<std::int32_t>(X), a_Y, static_cast<std::int32_t>(Z)};
    const auto [Entry, Inserted] = m_QueuedSandChecks.insert(Position);
    if (!Inserted) { return; }  // 去除重复请求
    try {
        m_SandChecks.push_back({Position, AgeInTicks() + SandStepTicks});
    } catch (...) {
        m_QueuedSandChecks.erase(Entry);
        throw;
    }
}

void World::RemoveBlockUpdateSubscriber(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber) {
    const auto Subscribers = m_BlockUpdateSubscribers.find(a_Chunk);
    assert(Subscribers != m_BlockUpdateSubscribers.end());
    Subscribers->second.erase(&a_Subscriber);

    if (Subscribers->second.empty()) {
        m_BlockUpdateSubscribers.erase(Subscribers);
        m_Chunks.at(a_Chunk).LastUsedTick = AgeInTicks();
    }
}
