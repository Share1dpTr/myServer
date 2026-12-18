#pragma once

#include "../Concurrency/ThreadPool.h"
#include "BlockUpdateDispatcher.h"
#include "ChunkManager.h"
#include "Simulator/SimulatorManager.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>

/** @brief 协调区块、模拟和方块订阅。加载期间释放世界锁，发布和操作时持锁。 */
class World {
   public:
    using ChunkSnapshot = ChunkManager::Snapshot;

    struct Stats {
        std::size_t           LoadedChunks;
        std::size_t           DirtyChunks;
        std::size_t           PendingSimulations;
        ChunkSaveQueue::Stats Saves;
        std::size_t           LoadingChunks;
    };
    [[nodiscard]] Stats GetStats() const;

    World();
    explicit World(const std::filesystem::path& a_SaveDirectory, SaveMode a_Mode = SaveMode::Asynchronous);
    World(ChunkManager::Generator        a_Generator,
          std::unique_ptr<IChunkStorage> a_Storage,
          SimulatorManager               a_Simulators,
          SaveMode                       a_Mode  = SaveMode::Synchronous,
          ChunkLoadOptions               a_Loads = {});

    // 等待调用前已排队的区块修改写完，不持有世界锁。无后端时没有待写任务。
    [[nodiscard]] bool Flush() { return m_Chunks.Flush(); }

    BlockUpdateDispatcher& BlockUpdates() { return m_Updates; }

    void                        Tick();                       // 由游戏线程调用，推进一次世界模拟。
    [[nodiscard]] std::uint64_t AgeInTicks() const noexcept;  // 本次运行已执行的世界刻数
    [[nodiscard]] std::size_t   LoadedChunkCount() const;     // 统计世界缓存中的区块，不包括被读者单独持有的旧快照

    /**
     * @brief 获取区块快照指针，如果有订阅者则登记订阅
     * @param[in] a_Coordinates 要读取的区块坐标。
     * @param[in] a_Subscriber 需要订阅这个区块的订阅者。为空表示仅获取快照。
     * @return 区块快照指针
     * @note 互斥操作，使用 `std::mutex` 上锁
     */
    [[nodiscard]] ChunkSnapshot GetChunkSnapshot(ChunkCoordinates a_Coordinates, BlockUpdateSubscription* a_Subscriber = nullptr);

    [[nodiscard]] std::shared_future<void> RequestChunk(ChunkCoordinates a_Chunk, std::weak_ptr<BlockUpdateSubscription::Wakeup> a_Wakeup = {});

    [[nodiscard]] ChunkSnapshot TryGetChunkSnapshot(ChunkCoordinates a_Chunk, BlockUpdateSubscription* a_Subscriber = nullptr);

    /**
     * @brief 读取指定世界方块坐标的方块，必要时生成所在区块。
     * @return Y 超出世界高度时返回 std::nullopt，否则返回方块类型。
     */
    [[nodiscard]] std::optional<BlockType> GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z);

    /**
     * @brief 写入方块，成功后通知该区块的其他订阅者。
     * @param a_Source 负责自行回复操作者的订阅，可为空。
     * @param a_Target 要写入的世界方块坐标。
     * @param a_Block 写入后的方块类型。
     * @return Y 无效、保存队列满或同步存储失败时返回 false。异步模式成功仅代表已接受修改。
     */
    [[nodiscard]] bool SetBlock(BlockPosition a_Target, BlockType a_Block, const BlockUpdateSubscription* a_Source = nullptr);

    // 在同一次加锁中检查支撑方块和空落点，再写入并发布更新。
    [[nodiscard]] bool TryPlaceBlock(BlockPosition                  a_Clicked,
                                     BlockPosition                  a_Target,
                                     BlockType                      a_Block,
                                     const BlockUpdateSubscription* a_Source = nullptr);

   private:
    class SimulationContext;
    using Wakeups = BlockUpdateDispatcher::Wakeups;

    bool SetBlockImpl(BlockPosition a_Position, BlockType a_Block, const BlockUpdateSubscription* a_Source, std::optional<BlockPosition> a_Support);

    // 调用方已持锁；只有提交成功后才安排模拟和通知。
    bool CommitBlockEdits(ChunkCoordinates                      a_Chunk,
                          std::span<const ChunkData::BlockEdit> a_Edits,
                          const BlockUpdateSubscription*        a_Source,
                          Wakeups&                              a_Wakeups);

    std::atomic<std::uint64_t> m_AgeInTicks{0};
    mutable std::mutex         m_Mutex;
    SimulatorManager           m_Simulators;  // 方块物理模拟器管理器
    ChunkManager               m_Chunks;      // 区块管理器
    BlockUpdateDispatcher      m_Updates;     // 订阅者管理器,负责订阅，注销和通知
    ThreadPool                 m_Loaders;
};
