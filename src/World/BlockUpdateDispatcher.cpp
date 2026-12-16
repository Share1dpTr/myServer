#include "BlockUpdateDispatcher.h"

#include <cassert>
#include <stdexcept>
#include <utility>

BlockUpdateDispatcher::BlockUpdateDispatcher(std::mutex& a_Mutex, OnIdle a_OnIdle) : m_Mutex(a_Mutex), m_OnIdle(std::move(a_OnIdle)) {}

// 登记订阅（需要world调用时持有锁）
void BlockUpdateDispatcher::SubscribeLocked(ChunkCoordinates a_Chunk, BlockUpdateSubscription& a_Subscriber) {
    if (&a_Subscriber.m_Dispatcher != this) { throw std::invalid_argument("Subscription belongs to a different world"); }
    auto& Box = a_Subscriber.m_Inbox;
    if (!Box.Chunks.insert(a_Chunk).second) { return; }
    try {
        m_Subscribers[a_Chunk].insert(&Box);
    } catch (...) {
        Box.Chunks.erase(a_Chunk);
        const auto It = m_Subscribers.find(a_Chunk);
        if (It != m_Subscribers.end() && It->second.empty()) { m_Subscribers.erase(It); }
        throw;
    }
}

/**
 * @brief 注销 `a_Inbox` 订阅的区块
 * @note 调用方需要保证互斥
 */
void BlockUpdateDispatcher::RemoveLocked(ChunkCoordinates a_Chunk, Inbox& a_Inbox) {
    const auto It = m_Subscribers.find(a_Chunk);
    assert(It != m_Subscribers.end());
    It->second.erase(&a_Inbox);
    if (It->second.empty()) {  // 该区块最后一个订阅者消失时卸载这个区块
        m_Subscribers.erase(It);
        m_OnIdle(a_Chunk);
    }
}

// 注销 `a_Inbox` 中，所有订阅的区块
// 一般在订阅管者更新理器 `BlockUpdateSubscription` 中析构时调用，用于处理玩家断开连接
void BlockUpdateDispatcher::Detach(Inbox& a_Inbox) {
    const std::lock_guard Lock(m_Mutex);
    for (const auto Chunk : a_Inbox.Chunks) { RemoveLocked(Chunk, a_Inbox); }
}

// 注销 `a_Inbox` 中指定区块的订阅
void BlockUpdateDispatcher::Forget(Inbox& a_Inbox, std::span<const ChunkCoordinates> a_Chunks) {
    const std::lock_guard Lock(m_Mutex);
    for (const auto Chunk : a_Chunks) {
        if (a_Inbox.Chunks.erase(Chunk)) { RemoveLocked(Chunk, a_Inbox); }
    }
    a_Inbox.RemoveUnsubscribed();
}

// 一次性取出收件箱中所有待发送的方块更新事件，并重置收件箱状态。
bool BlockUpdateDispatcher::Drain(Inbox& a_Inbox, std::vector<BlockUpdateSubscription::Update>& a_Updates) {
    const std::lock_guard Lock(m_Mutex);
    return a_Inbox.Drain(a_Updates);
}

// 向所有订阅者广播该区块已更新
void BlockUpdateDispatcher::PublishLocked(BlockUpdateSubscription::Update a_Update, const BlockUpdateSubscription* a_Source, Wakeups& a_Wakeups) {
    const auto It = m_Subscribers.find(a_Update.Chunk);
    if (It == m_Subscribers.end()) { return; }
    for (auto* Subscriber : It->second) {
        if (a_Source && Subscriber == &a_Source->m_Inbox) { continue; }
        if (auto Wakeup = Subscriber->Enqueue(a_Update)) { a_Wakeups.push_back(std::move(Wakeup)); }
    }
}
