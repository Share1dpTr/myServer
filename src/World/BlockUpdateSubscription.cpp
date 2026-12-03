#include "BlockUpdateSubscription.h"

#include "World.h"

#include <cstddef>
#include <mutex>
#include <utility>

BlockUpdateSubscription::BlockUpdateSubscription(World& a_World, std::shared_ptr<Wakeup> a_Wakeup)
    : m_World(a_World), m_Wakeup(std::move(a_Wakeup)) {}

BlockUpdateSubscription::~BlockUpdateSubscription() {
    const std::lock_guard Lock(m_World.m_Mutex);
    for (const auto Chunk : m_Chunks) { m_World.RemoveBlockUpdateSubscriber(Chunk, *this); }
}

void BlockUpdateSubscription::ForgetChunks(std::span<const ChunkCoordinates> a_Chunks) {
    if (a_Chunks.empty()) { return; }

    const std::lock_guard Lock(m_World.m_Mutex);
    for (const auto Chunk : a_Chunks) {
        if (m_Chunks.erase(Chunk) != 0) { m_World.RemoveBlockUpdateSubscriber(Chunk, *this); }
    }
    std::erase_if(m_Pending, [&](const Update& a_Update) {
        if (m_Chunks.contains(a_Update.Chunk)) { return false; }
        m_PendingPositions.erase(a_Update.Position);
        return true;
    });
    if (m_Pending.empty() && !m_Overflowed) { m_HasPending.store(false); }
}

std::shared_ptr<BlockUpdateSubscription::Wakeup> BlockUpdateSubscription::Enqueue(Update a_Update) {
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
    if (m_HasPending.exchange(true)) { return nullptr; }  // 已经有待发送的方块事件，直接返回 nullptr，保证在有数据时只唤醒一次。
    return m_Wakeup;
}

bool BlockUpdateSubscription::TakePending(std::vector<Update>& a_Updates) {
    a_Updates.clear();
    if (!m_HasPending.load()) { return true; }

    // m_Wakeup 的清空Consume() 放在PlaySession::RunPlayLoop()的末尾了，提前唤醒

    const std::lock_guard Lock(m_World.m_Mutex);
    if (m_Overflowed) { return false; }

    m_Pending.swap(a_Updates);
    m_PendingPositions.clear();
    m_HasPending.store(false);
    return true;
}
