#pragma once

#include "BlockPosition.h"
#include "ChunkCoordinates.h"

#include <atomic>
#include <cstddef>
#include <memory>
#include <span>
#include <unordered_set>
#include <vector>

class World;
class BlockUpdateDispatcher;

/** @brief
 * 每个玩家连接的方块更新收件箱。它记录这个连接订阅了哪些区块，以及这些区块里哪些方块变了、需要发给客户端。它自己不修改方块，也不直接发网络包。
 *
 * */
class BlockUpdateSubscription {
   public:
    static constexpr std::size_t MaxPendingUpdates = 4096;

    /**
     * @brief 表示某个区块内的某个方块状态需要更新，比如挖掘和放置方块
     * @param Position 方块坐标
     * @param Chunk 区块位置
     */
    struct Update {
        BlockPosition    Position;
        ChunkCoordinates Chunk;
    };

    // 通知可能来自多个写线程，且可能晚于本批更新的消费或订阅的销毁。
    class Wakeup {
       public:
        virtual ~Wakeup()              = default;
        virtual void Notify() noexcept = 0;
    };

    // 世界及其分发器的生命周期必须长于订阅者。
    explicit BlockUpdateSubscription(World& a_World, std::shared_ptr<Wakeup> a_Wakeup = {});
    ~BlockUpdateSubscription();

    BlockUpdateSubscription(const BlockUpdateSubscription&)            = delete;
    BlockUpdateSubscription& operator=(const BlockUpdateSubscription&) = delete;

    /**
     * @brief 取消指定区块的订阅，并丢弃这些区块尚未发送的更新。
     * @param a_Chunks 需要删除的区块位置
     */
    void ForgetChunks(std::span<const ChunkCoordinates> a_Chunks);

    /**
     * @brief 取出待发送的方块位置。同一批内每个世界坐标只出现一次，保留首次变更顺序。
     *
     * 事件只包含方块坐标和所在区块，不包含方块类型；调用方应根据坐标读取
     * 世界当前状态后再发送给客户端，以避免延迟事件覆盖更新的状态。
     *
     * @param[out] a_Updates 用于接收本批待发送事件；返回前总会被清空或覆盖。
     * @return 若不同待发位置的数量超过队列上限，返回 false，调用方应结束当前连接。
     * @note 互斥操作，使用 `std::mutex` 上锁
     */
    [[nodiscard]] bool TakePending(std::vector<Update>& a_Updates);

   private:
    friend class BlockUpdateDispatcher;

    // 分发器仅登记收件箱，在订阅析构时先注销再销毁收件箱。
    struct Inbox {
        std::shared_ptr<Wakeup>                                    Signal;
        std::atomic<bool>                                          HasPending{false};  // 记录是否有待发送的方块事件，保证在有数据时只唤醒一次
        std::unordered_set<ChunkCoordinates, ChunkCoordinatesHash> Chunks;             // 此连接已经订阅的区块

        // 以下操作在分发器持锁时调用，返回的唤醒对象由世界在解锁后通知。

        [[nodiscard]] std::shared_ptr<Wakeup> Enqueue(Update a_Update);
        void                                  RemoveUnsubscribed();
        bool                                  Drain(std::vector<Update>& a_Updates);

       private:
        std::vector<Update>                                  m_Pending;           // 待更新方块事件的缓冲 (通常包含方块操作的事件)
        std::unordered_set<BlockPosition, BlockPositionHash> m_PendingPositions;  // 待更新方块事件位置表
        bool                                                 m_Overflowed = false;
    };

    BlockUpdateDispatcher& m_Dispatcher;
    Inbox                  m_Inbox;
};
