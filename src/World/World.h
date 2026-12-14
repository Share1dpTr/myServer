#pragma once

#include "BlockPosition.h"
#include "BlockUpdateSubscription.h"
#include "ChunkData.h"
#include "Storage/ChunkStorage.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/** @brief 保存所有连接共享的内存区块，按需生成缺失的区块。 */
class World {
   public:
    using ChunkSnapshot = std::shared_ptr<const ChunkData>;

    World() = default;
    explicit World(const std::filesystem::path& a_SaveDirectory) : m_Storage(std::in_place, a_SaveDirectory) {}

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

    /**
     * @brief 读取指定世界方块坐标的方块，必要时生成所在区块。
     * @return Y 超出世界高度时返回 std::nullopt，否则返回方块类型。
     */
    [[nodiscard]] std::optional<BlockType> GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z);

    /**
     * @brief 写入指定世界方块坐标上的方块，必要时生成所在区块。然后通知所有这个区块的订阅者方块已经修改，并更新其待发送缓冲
     * `BlockUpdateSubscription::m_Pending`
     * @param a_Source 负责自行回复操作者的订阅，可为空。
     * @param a_Target 要写入的世界方块坐标。
     * @param a_Block 写入后的方块类型。
     * @return Y 超出世界高度时返回 false，否则返回 true。
     */
    [[nodiscard]] bool SetBlock(BlockPosition a_Target, BlockType a_Block, const BlockUpdateSubscription* a_Source = nullptr);

    // 在同一次加锁中检查支撑方块和空落点，再写入并发布更新。
    [[nodiscard]] bool TryPlaceBlock(BlockPosition                  a_Clicked,
                                     BlockPosition                  a_Target,
                                     BlockType                      a_Block,
                                     const BlockUpdateSubscription* a_Source = nullptr);

   private:
    friend class BlockUpdateSubscription;

    struct CachedChunk {
        std::shared_ptr<ChunkData> Data;
        std::uint64_t              LastUsedTick;
        bool                       HasUnsavedEdits = false;  // 是否有保存到磁盘的操作
        bool                       Published       = false;  // 当前这份区块数据是否已经作为只读快照提供给外部读取者。
    };

    /**
     * @brief 从 `m_Chunks` 获取 `a_Coordinates` 对应的区块数据，如果不存在则新增一个区块
     * @return 对应区块数据 `ChunkData` 的引用
     * @note 需要由调用方保证互斥操作
     */
    CachedChunk& GetOrGenerateChunk(ChunkCoordinates a_Coordinates);

    /**
     * @brief 在 `m_Mutex` 保护下写入方块，并按需校验支撑方块和发布更新。
     *
     * 这是 `SetBlock` 与 `TryPlaceBlock` 共用的内部实现：
     *
     * - 普通写入将 `a_Support` 传为空，不附加放置检查；
     *
     * - 放置操作传入被点击的支撑方块，要求目标位置当前为空气且支撑方块非空气。
     *
     * 方块确实发生变化后，会向目标区块除 `a_Source` 外的所有订阅者
     * `Enqueue` 一个 `Update`。若新旧方块相同，则直接返回成功而不发布更新。
     *
     * @param a_Position 要写入的世界方块坐标。
     * @param a_Block 写入后的方块类型。
     * @param a_Source 发起操作的订阅者；为空时通知该区块的所有订阅者。
     * @param a_Support 可选的支撑方块坐标，仅放置操作使用。该坐标应与目标相邻，
     *                  相邻关系由调用方负责保证。
     * @return 写入成功、新旧值相同或没有订阅者时返回 true；目标 Y 超出世界高度、
     *         目标位置已被占用、支撑坐标无效或支撑方块为空气时返回 false。
     * @note 目标和支撑方块的检查与写入在同一把锁内完成，避免放置期间世界状态
     *       被其他连接修改。
     */
    bool SetBlockImpl(BlockPosition a_Position, BlockType a_Block, const BlockUpdateSubscription* a_Source, std::optional<BlockPosition> a_Support);

    using Wakeups = std::vector<std::shared_ptr<BlockUpdateSubscription::Wakeup>>;

    // 调用方持有 m_Mutex；先保存整批修改，再更新世界及订阅。调用方解锁后负责唤醒。
    bool CommitBlockEdits(CachedChunk&                          a_Chunk,
                          std::span<const ChunkData::BlockEdit> a_Edits,
                          const BlockUpdateSubscription*        a_Source,
                          Wakeups&                              a_Wakeups);

    // 调用方持有 m_Mutex；这里只排队，实际下落条件在 Tick 时判断。
    void QueueSandCheck(ChunkCoordinates a_Chunk, std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ);

    // 调用方持有 m_Mutex，且订阅者已登记在此区块。
    void RemoveBlockUpdateSubscriber(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber);

    void EvictIdleChunks(std::uint64_t a_Tick);

    using Subscribers = std::unordered_set<BlockUpdateSubscription*>;  // 裸指针只登记订阅者，不拥有订阅者

    struct SandCheck {
        BlockPosition Position;
        std::uint64_t DueTick;
    };

    std::atomic<std::uint64_t>                                              m_AgeInTicks{0};
    std::optional<ChunkStorage>                                             m_Storage;  // 区块保存器
    mutable std::mutex                                                      m_Mutex;
    std::uint64_t                                                           m_NextChunkRevision = 1;
    std::unordered_map<ChunkCoordinates, CachedChunk, ChunkCoordinatesHash> m_Chunks;
    std::unordered_map<ChunkCoordinates, Subscribers, ChunkCoordinatesHash> m_BlockUpdateSubscribers;  // 每个区块包含的订阅者
    std::deque<SandCheck>                                                   m_SandChecks;              // 按到期刻数排列
    std::unordered_set<BlockPosition, BlockPositionHash>                    m_QueuedSandChecks;
};
