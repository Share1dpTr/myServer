#include "World.h"

#include "FlatWorld.h"
#include "Storage/ChunkStorage.h"

#include <utility>

// 模拟器只能通过此上下文访问已加载的区块，不调用会重复获取世界锁的公开接口。
class World::SimulationContext final : public ISimulationContext {
   public:
    SimulationContext(World& a_World, Wakeups& a_Wakeups) : m_World(a_World), m_Wakeups(a_Wakeups) {}

    BlockType ReadBlock(ChunkCoordinates a_Chunk, int a_LocalX, int a_Y, int a_LocalZ) const override {
        return m_World.m_Chunks.Loaded(a_Chunk).GetBlock(a_LocalX, a_Y, a_LocalZ);
    }

    bool Commit(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) override {
        return m_World.CommitBlockEdits(a_Chunk, a_Edits, nullptr, m_Wakeups);
    }

   private:
    World&   m_World;
    Wakeups& m_Wakeups;
};

World::World() : World(FlatWorld::FillTerrain, nullptr, SimulatorManager::Defaults(), SaveMode::Synchronous, {.ParallelGeneration = true}) {}

World::World(const std::filesystem::path& a_SaveDirectory, SaveMode a_Mode)
    : World(FlatWorld::FillTerrain,
            std::make_unique<ChunkStorage>(a_SaveDirectory),
            SimulatorManager::Defaults(),
            a_Mode,
            {.ParallelGeneration = true}) {}

World::World(ChunkManager::Generator        a_Generator,
             std::unique_ptr<IChunkStorage> a_Storage,
             SimulatorManager               a_Simulators,
             SaveMode                       a_Mode,
             ChunkLoadOptions               a_Loads)
    : m_Simulators(std::move(a_Simulators)),
      m_Chunks(
          std::move(a_Generator),
          std::move(a_Storage),
          [this](const ChunkData& Chunk, std::uint64_t Tick) { m_Simulators.OnChunkLoaded(Chunk, Tick); },
          a_Mode,
          a_Loads.ParallelGeneration),
      m_Updates(m_Mutex, [this](ChunkCoordinates Chunk) { m_Chunks.Touch(Chunk, AgeInTicks()); }),
      m_Loaders(a_Loads.Workers, a_Loads.QueueCapacity) {}

void World::Tick() {
    Wakeups PendingWakeups;
    {
        const std::lock_guard Lock(m_Mutex);
        const auto            Tick = m_AgeInTicks.fetch_add(1, std::memory_order_relaxed) + 1;
        SimulationContext     Context(*this, PendingWakeups);
        m_Simulators.Tick(Context, Tick);
        m_Chunks.EvictIdle(Tick,
                           [this](ChunkCoordinates Chunk) { return m_Updates.HasSubscribersLocked(Chunk) || m_Simulators.HasPendingTasks(Chunk); });
    }
    for (const auto& Wakeup : PendingWakeups) { Wakeup->Notify(); }
}

std::uint64_t World::AgeInTicks() const noexcept {
    return m_AgeInTicks.load(std::memory_order_relaxed);
}

std::size_t World::LoadedChunkCount() const {
    const std::lock_guard Lock(m_Mutex);
    return m_Chunks.Size();
}

World::Stats World::GetStats() const {
    const std::lock_guard Lock(m_Mutex);
    const auto            Storage = m_Chunks.GetStorageStats();
    return {m_Chunks.Size(), Storage.DirtyChunks, m_Simulators.PendingTaskCount(), Storage.Saves, m_Chunks.LoadingCount()};
}

// 请求异步加载区块，无需线程等待
std::shared_future<void> World::RequestChunk(ChunkCoordinates a_Chunk, std::weak_ptr<BlockUpdateSubscription::Wakeup> a_Wakeup) {
    const std::lock_guard Lock(m_Mutex);
    return m_Chunks.RequestLoad(a_Chunk, std::move(a_Wakeup), m_Loaders, m_Mutex, m_AgeInTicks);
}

// 尝试获取一个已经加载到内存中的区块只读快照，不等待加载完成，如果不在内存中直接返回空，一般用于异步加载
World::ChunkSnapshot World::TryGetChunkSnapshot(ChunkCoordinates a_Chunk, BlockUpdateSubscription* a_Subscriber) {
    const std::lock_guard Lock(m_Mutex);
    if (!m_Chunks.Contains(a_Chunk)) { return {}; }
    m_Chunks.Touch(a_Chunk, AgeInTicks());
    auto Snapshot = m_Chunks.GetSnapshot(a_Chunk);
    if (a_Subscriber) { m_Updates.SubscribeLocked(a_Chunk, *a_Subscriber); }
    return Snapshot;
}

World::ChunkSnapshot World::GetChunkSnapshot(ChunkCoordinates a_Coordinates, BlockUpdateSubscription* a_Subscriber) {
    std::unique_lock Lock(m_Mutex);
    m_Chunks.EnsureLoaded(a_Coordinates, Lock, m_AgeInTicks);  // 保证加载区块，从内存/磁盘 或者直接生成一块新的区块
    auto Snapshot = m_Chunks.GetSnapshot(a_Coordinates);
    if (a_Subscriber) { m_Updates.SubscribeLocked(a_Coordinates, *a_Subscriber); }
    return Snapshot;
}

std::optional<BlockType> World::GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z) {
    if (!ChunkData::IsValidY(a_Y)) { return std::nullopt; }

    const auto X = SplitBlockCoordinate(a_X);
    const auto Z = SplitBlockCoordinate(a_Z);

    std::unique_lock       Lock(m_Mutex);
    const ChunkCoordinates Coordinates{X.Chunk, Z.Chunk};
    m_Chunks.EnsureLoaded(Coordinates, Lock, m_AgeInTicks);
    return m_Chunks.Loaded(Coordinates).GetBlock(X.Local, a_Y, Z.Local);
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
    if (a_Support) {
        if (!ChunkData::IsValidY(a_Support->Y)) { return false; }
        const auto             SupportX = SplitBlockCoordinate(a_Support->X);
        const auto             SupportZ = SplitBlockCoordinate(a_Support->Z);
        const ChunkCoordinates Support{SupportX.Chunk, SupportZ.Chunk};
        // 第二次加载可能释放锁，期间第一个区块可能被回收或修改。两者都就绪后再读取。
        do {
            m_Chunks.EnsureLoaded(Coordinates, Lock, m_AgeInTicks);
            m_Chunks.EnsureLoaded(Support, Lock, m_AgeInTicks);
        } while (!m_Chunks.Contains(Coordinates));
        if (m_Chunks.Loaded(Support).GetBlock(SupportX.Local, a_Support->Y, SupportZ.Local) == BlockType::Air) { return false; }
    } else {
        m_Chunks.EnsureLoaded(Coordinates, Lock, m_AgeInTicks);
    }
    const auto Current = m_Chunks.Loaded(Coordinates).GetBlock(X.Local, a_Position.Y, Z.Local);
    if (a_Support && Current != BlockType::Air) { return false; }
    if (Current == a_Block) { return true; }

    const ChunkData::BlockEdit Edit{X.Local, a_Position.Y, Z.Local, a_Block};
    Wakeups                    PendingWakeups;
    if (!CommitBlockEdits(Coordinates, std::span(&Edit, 1), a_Source, PendingWakeups)) { return false; }
    Lock.unlock();
    for (const auto& Wakeup : PendingWakeups) { Wakeup->Notify(); }
    return true;
}

bool World::CommitBlockEdits(ChunkCoordinates                      a_Chunk,
                             std::span<const ChunkData::BlockEdit> a_Edits,
                             const BlockUpdateSubscription*        a_Source,
                             Wakeups&                              a_Wakeups) {
    if (!m_Chunks.Commit(a_Chunk, a_Edits)) { return false; }

    const auto& Data = m_Chunks.Loaded(a_Chunk);
    for (const auto& Edit : a_Edits) {
        m_Simulators.OnBlockChanged(Data, Edit, AgeInTicks());
        const BlockPosition Position{a_Chunk.X * ChunkCoordinates::Width + Edit.LocalX, Edit.Y, a_Chunk.Z * ChunkCoordinates::Width + Edit.LocalZ};
        m_Updates.PublishLocked({Position, a_Chunk}, a_Source, a_Wakeups);
    }
    return true;
}
