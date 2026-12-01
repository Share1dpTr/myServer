#pragma once

#include "BlockPosition.h"
#include "ChunkData.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class BlockUpdateSubscription;

/** @brief 保存所有连接共享的内存区块，按需生成缺失的区块。 */
class World {
   public:
    /**
     * @brief 让订阅者 `a_Subscriber` 获取区块快照，同时登记订阅区块 `m_BlockUpdateSubscribers` 方便后续发布者更新通知订阅者
     * @return `a_Coordinates` 对应区块数据的拷贝
     * @note 互斥操作，使用 `std::mutex` 上锁
     */
    [[nodiscard]] ChunkData GetChunkSnapshot(ChunkCoordinates a_Coordinates, BlockUpdateSubscription* a_Subscriber = nullptr);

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

    /**
     * @brief 从 `m_Chunks` 获取 `a_Coordinates` 对应的区块数据，如果不存在则新增一个区块
     * @return 对应区块数据 `ChunkData` 的引用
     */
    ChunkData& GetOrGenerateChunk(ChunkCoordinates a_Coordinates);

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

    // 调用方持有 m_Mutex，且订阅者已登记在此区块。
    void RemoveBlockUpdateSubscriber(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber);

    using Subscribers = std::unordered_set<BlockUpdateSubscription*>;

    std::mutex                                                              m_Mutex;
    std::unordered_map<ChunkCoordinates, ChunkData, ChunkCoordinatesHash>   m_Chunks;
    std::unordered_map<ChunkCoordinates, Subscribers, ChunkCoordinatesHash> m_BlockUpdateSubscribers;  // 每个区块包含的订阅者
};

/** @brief 一个 Play 连接的区块订阅和待发送方块位置，生命周期短于所属世界。 */
class BlockUpdateSubscription {
   public:
    /**
     * @brief 表示某个区块内的某个方块状态需要更新，比如挖掘和放置方块
     * @param Position 方块坐标
     * @param Chunk 区块位置
     */
    struct Update {
        BlockPosition    Position;
        ChunkCoordinates Chunk;
    };

    explicit BlockUpdateSubscription(World& a_World);
    ~BlockUpdateSubscription();

    BlockUpdateSubscription(const BlockUpdateSubscription&)            = delete;
    BlockUpdateSubscription& operator=(const BlockUpdateSubscription&) = delete;

    [[nodiscard]] int WakeFd() const { return m_WakeFd; }

    /**
     * @brief 从订阅者的哈希表 `m_Chunks` 中删除区块，在发布者 `m_World` 的区块登记哈希表 `.m_BlockUpdateSubscribers` 中删除自己。最后在 `m_Pending`
     * 中 删除所有包含在 `a_Chunks` 区块内的待更新方块事件
     * @param a_Chunks 需要删除的区块位置
     */
    void ForgetChunks(std::span<const ChunkCoordinates> a_Chunks);

    /**
     * @brief 取出当前待发送的方块位置事件，并清除 eventfd 唤醒状态。
     *
     * 函数会先清空 `a_Updates`。若原子标志 `m_HasPending` 为 false，表示没有
     * 新事件，直接返回成功且不会访问待发队列或 eventfd。否则在
     * `m_World.m_Mutex` 保护下检查队列溢出、消费 eventfd 中的唤醒计数，并
     * 通过交换把 `m_Pending` 中的全部事件移动到 `a_Updates`。
     *
     * 事件只包含方块坐标和所在区块，不包含方块类型；调用方应根据坐标读取
     * 世界当前状态后再发送给客户端，以避免延迟事件覆盖更新的状态。
     *
     * @param[out] a_Updates 用于接收本批待发送事件；返回前总会被清空或覆盖。
     * @return 成功取得事件或没有待处理事件时返回 true；待发队列曾溢出，
     *         或读取 eventfd 失败时返回 false，调用方应结束当前连接。
     * @note 读取与交换完成后会将 `m_HasPending` 重置为 false，使后续
     *       `Enqueue` 能够再次写入 eventfd 唤醒连接线程。
     */
    [[nodiscard]] bool TakePending(std::vector<Update>& a_Updates);

   private:
    friend class World;

    /**
     * @brief  通知该订阅者更新待发送缓冲`m_Pending`
     * @note 内部无锁，需要在 `m_World.m_Mutex` 保护下调用
     */
    void Enqueue(Update a_Update);

    World&                                                     m_World;
    int                                                        m_WakeFd;  // 用来在另一个线程修改方块时，唤醒当前连接的 Play 事件循环 < 0表示创建失败
    std::atomic<bool>                                          m_HasPending{false};
    std::unordered_set<ChunkCoordinates, ChunkCoordinatesHash> m_Chunks;   // 待更新区块的哈希表
    std::vector<Update>                                        m_Pending;  // 待更新方块事件的缓冲 (通常包含方块操作的事件)
    bool                                                       m_Overflowed = false;
};
