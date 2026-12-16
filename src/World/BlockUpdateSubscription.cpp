#include "BlockUpdateSubscription.h"

#include "BlockUpdateDispatcher.h"
#include "World.h"

#include <cstddef>
#include <utility>

/**
 * @brief 清理已经取消订阅的区块中，尚未发送给客户端的方块更新事件。
 */
void BlockUpdateSubscription::Inbox::RemoveUnsubscribed() {
    std::erase_if(m_Pending, [&](const Update& a_Update) {
        if (Chunks.contains(a_Update.Chunk)) { return false; }
        m_PendingPositions.erase(a_Update.Position);
        return true;
    });
    if (m_Pending.empty() && !m_Overflowed) { HasPending.store(false); }
}

// 一次性取出收件箱中所有待发送的方块更新事件，并重置收件箱状态。
bool BlockUpdateSubscription::Inbox::Drain(std::vector<Update>& a_Updates) {
    if (m_Overflowed) { return false; }
    m_Pending.swap(a_Updates);
    m_PendingPositions.clear();
    HasPending.store(false);
    return true;
}

BlockUpdateSubscription::BlockUpdateSubscription(World& a_World, std::shared_ptr<Wakeup> a_Wakeup) : m_Dispatcher(a_World.BlockUpdates()) {
    m_Inbox.Signal = std::move(a_Wakeup);
}

BlockUpdateSubscription::~BlockUpdateSubscription() {
    m_Dispatcher.Detach(m_Inbox);
}

void BlockUpdateSubscription::ForgetChunks(std::span<const ChunkCoordinates> a_Chunks) {
    if (!a_Chunks.empty()) { m_Dispatcher.Forget(m_Inbox, a_Chunks); }
}

std::shared_ptr<BlockUpdateSubscription::Wakeup> BlockUpdateSubscription::Inbox::Enqueue(Update a_Update) {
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
    if (HasPending.exchange(true)) { return nullptr; }
    return Signal;
}

bool BlockUpdateSubscription::TakePending(std::vector<Update>& a_Updates) {
    a_Updates.clear();
    return !m_Inbox.HasPending.load() || m_Dispatcher.Drain(m_Inbox, a_Updates);
}
