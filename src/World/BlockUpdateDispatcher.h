#pragma once

#include "BlockUpdateSubscription.h"

#include <functional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

// 方块更新事件分发器，负责管理区块与订阅者之间的关系。
//
// 主要职责：
//
// 登记和取消区块订阅。
// 方块发生变化时，将更新事件分发给订阅该区块的玩家。
// 最后一个订阅者离开时，通知区块管理器刷新空闲时间。
class BlockUpdateDispatcher {
    using Inbox = BlockUpdateSubscription::Inbox;

   public:
    using Wakeups = std::vector<std::shared_ptr<BlockUpdateSubscription::Wakeup>>;
    using OnIdle  = std::function<void(ChunkCoordinates)>;

    BlockUpdateDispatcher(std::mutex& a_Mutex, OnIdle a_OnIdle);
    BlockUpdateDispatcher(const BlockUpdateDispatcher&)            = delete;
    BlockUpdateDispatcher& operator=(const BlockUpdateDispatcher&) = delete;

    // 连接线程入口：在内部加锁。

    void Detach(Inbox& a_Inbox);
    void Forget(Inbox& a_Inbox, std::span<const ChunkCoordinates> a_Chunks);
    bool Drain(Inbox& a_Inbox, std::vector<BlockUpdateSubscription::Update>& a_Updates);

   private:
    friend class World;

    void SubscribeLocked(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber);
    void RemoveLocked(ChunkCoordinates a_Chunk, Inbox& a_Inbox);
    bool HasSubscribersLocked(ChunkCoordinates a_Chunk) const { return m_Subscribers.contains(a_Chunk); }
    void PublishLocked(BlockUpdateSubscription::Update a_Update, const BlockUpdateSubscription* a_Source, Wakeups& a_Wakeups);

    std::mutex&                                                                            m_Mutex;
    OnIdle                                                                                 m_OnIdle;
    std::unordered_map<ChunkCoordinates, std::unordered_set<Inbox*>, ChunkCoordinatesHash> m_Subscribers;
};
