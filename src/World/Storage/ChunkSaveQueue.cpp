#include "ChunkSaveQueue.h"

#include <algorithm>
#include <iostream>
#include <vector>

namespace {
using namespace std::chrono_literals;
constexpr auto BatchDelay = 50ms;
constexpr auto RetryDelay = 1s;

std::size_t Index(const ChunkData::BlockEdit& a_Edit) {
    return static_cast<std::size_t>(a_Edit.Y - ChunkData::MinY) * ChunkData::ColumnCount + a_Edit.LocalZ * ChunkData::SectionSize + a_Edit.LocalX;
}
}  // namespace

ChunkSaveQueue::ChunkSaveQueue(IChunkStorage& a_Backend, std::size_t a_MaxChunks, std::size_t a_MaxEdits)
    : m_Backend(a_Backend), m_MaxChunks(a_MaxChunks), m_MaxEdits(a_MaxEdits), m_Worker([this] { Run(); }) {}

ChunkSaveQueue::~ChunkSaveQueue() {
    if (!Flush()) { std::cerr << "Shutdown: unsaved chunks remain: " << GetStats().PendingChunks << '\n'; }
    {
        const std::lock_guard Lock(m_Mutex);
        m_Stop = true;
    }
    m_Work.notify_one();
    // m_Worker 最后构造、最先析构，在其他成员和存储后端释放前 join。
}

bool ChunkSaveQueue::Enqueue(ChunkCoordinates a_Chunk, std::uint64_t a_Revision, std::span<const ChunkData::BlockEdit> a_Edits) {
    if (a_Edits.empty()) { return true; }
    const std::lock_guard Lock(m_Mutex);
    const auto            It = m_Entries.find(a_Chunk);
    // 判断版本号是否合法以及队列是否已满
    if (!a_Revision || (It != m_Entries.end() && a_Revision <= It->second.Revision) || (It == m_Entries.end() && m_Entries.size() >= m_MaxChunks)) {
        ++m_Stats.Rejected;
        return false;
    }

    // 先在独立容器中分配新节点。容量不足时不能只接受沙子移动的一半；
    // 已在待写表中的位置仍可覆盖，正在写盘的旧批次则单独计数。
    Edits Added;
    for (const auto& Edit : a_Edits) {
        const auto Key = Index(Edit);
        if (It != m_Entries.end() && It->second.Pending.contains(Key)) { continue; }
        Added.try_emplace(Key, Edit);
        if (Added.size() > m_MaxEdits - m_Stats.PendingEdits) {
            ++m_Stats.Rejected;
            return false;
        }
    }
    auto&      Item  = m_Entries[a_Chunk];
    const bool First = Item.Pending.empty();
    if (First) { Item.Due = Clock::now() + BatchDelay; }
    m_Stats.PendingEdits += Added.size();
    Item.Pending.merge(Added);
    for (const auto& Edit : a_Edits) { Item.Pending.at(Index(Edit)) = Edit; }
    Item.Revision = a_Revision;
    if (First) { m_Work.notify_one(); }
    return true;
}

bool ChunkSaveQueue::IsDirty(ChunkCoordinates a_Chunk) const {
    const std::lock_guard Lock(m_Mutex);
    return m_Entries.contains(a_Chunk);
}

ChunkSaveQueue::Stats ChunkSaveQueue::GetStats() const {
    const std::lock_guard Lock(m_Mutex);
    auto                  Result = m_Stats;
    Result.PendingChunks         = m_Entries.size();
    return Result;
}

bool ChunkSaveQueue::Flush() {
    const std::lock_guard Serialize(m_FlushMutex);
    std::unique_lock      Lock(m_Mutex);
    m_FlushFailed    = false;
    m_FlushRemaining = m_Entries.size();
    for (auto& [Chunk, Item] : m_Entries) { Item.FlushRevision = Item.Revision; }
    m_Work.notify_one();
    m_Drained.wait(Lock, [this] { return m_FlushRemaining == 0; });
    return !m_FlushFailed;
}

bool ChunkSaveQueue::Save(ChunkCoordinates a_Chunk, const Edits& a_Batch) {
    try {
        std::vector<ChunkData::BlockEdit> Changes;
        Changes.reserve(a_Batch.size());
        for (const auto& [Key, Edit] : a_Batch) { Changes.push_back(Edit); }
        m_Backend.SaveBlocks(a_Chunk, Changes);
        return true;
    } catch (const std::exception& Error) {
        std::cerr << "Could not save chunk (" << a_Chunk.X << ", " << a_Chunk.Z << "): " << Error.what() << '\n';
        return false;
    }
}

void ChunkSaveQueue::Run() {
    std::unique_lock Lock(m_Mutex);
    while (!m_Stop) {
        if (m_Entries.empty()) {
            m_Work.wait(Lock);
            continue;
        }
        // Flush 目标优先，普通写入按首次修改时间调度，持续修改不会推迟写入。
        const auto Next = std::ranges::min_element(
            m_Entries, {}, [](const auto& Pair) { return Pair.second.FlushRevision ? Clock::time_point::min() : Pair.second.Due; });
        auto& Item = Next->second;
        if (!Item.FlushRevision && Clock::now() < Item.Due) {
            const auto Due = Item.Due;
            m_Work.wait_until(Lock, Due);
            continue;
        }

        const auto Chunk    = Next->first;
        const auto Revision = Item.Revision;
        Edits      Batch;
        Batch.swap(Item.Pending);
        const auto BatchSize = Batch.size();
        // 只有本线程删除条目。unordered_map 扩容不影响 Item 引用，不能跨解锁使用 Next。
        Lock.unlock();
        const bool Success = Save(Chunk, Batch);
        if (Success) { Batch.clear(); }
        Lock.lock();

        if (Item.FlushRevision && (!Success || Revision >= Item.FlushRevision)) {
            Item.FlushRevision = 0;
            m_FlushFailed |= !Success;
            if (--m_FlushRemaining == 0) { m_Drained.notify_one(); }
        }
        if (Success) {
            ++m_Stats.SavedBatches;
            m_Stats.PendingEdits -= BatchSize;
            if (Item.Revision == Revision) { m_Entries.erase(Chunk); }
        } else {
            ++m_Stats.Failures;
            // merge 仅补回未被新修改覆盖的位置，旧值不能覆盖新值。
            Item.Pending.merge(Batch);
            m_Stats.PendingEdits -= Batch.size();
            Item.Due = Clock::now() + RetryDelay;
        }
    }
}
