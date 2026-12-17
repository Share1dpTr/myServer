#pragma once

#include "IChunkStorage.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

// 单写线程。待写和正在写的区块都保留在表中，直到最新版本保存成功。
class ChunkSaveQueue {
   public:
    struct Stats {
        std::size_t   PendingChunks = 0;
        std::size_t   PendingEdits  = 0;
        std::uint64_t SavedBatches  = 0;
        std::uint64_t Failures      = 0;
        std::uint64_t Rejected      = 0;
    };

    explicit ChunkSaveQueue(IChunkStorage& a_Backend, std::size_t a_MaxChunks = 1024, std::size_t a_MaxEdits = 262144);
    ~ChunkSaveQueue();

    // 调用方按递增版本提交。队列满时拒绝整批修改，不等待磁盘。
    [[nodiscard]] bool  Enqueue(ChunkCoordinates a_Chunk, std::uint64_t a_Revision, std::span<const ChunkData::BlockEdit> a_Edits);
    [[nodiscard]] bool  IsDirty(ChunkCoordinates a_Chunk) const;
    [[nodiscard]] Stats GetStats() const;
    [[nodiscard]] bool  Flush();

   private:
    using Clock = std::chrono::steady_clock;
    using Edits = std::map<std::size_t, ChunkData::BlockEdit>;
    struct Entry {
        Edits             Pending;
        Clock::time_point Due{};
        std::uint64_t     Revision      = 0;
        std::uint64_t     FlushRevision = 0;
    };

    void Run();
    bool Save(ChunkCoordinates a_Chunk, const Edits& a_Batch);

    IChunkStorage&                                                    m_Backend;
    const std::size_t                                                 m_MaxChunks, m_MaxEdits;
    mutable std::mutex                                                m_Mutex;
    std::condition_variable                                           m_Work, m_Drained;
    std::unordered_map<ChunkCoordinates, Entry, ChunkCoordinatesHash> m_Entries;
    Stats                                                             m_Stats;
    std::mutex                                                        m_FlushMutex;
    std::size_t                                                       m_FlushRemaining = 0;
    bool                                                              m_FlushFailed    = false;
    bool                                                              m_Stop           = false;
    std::jthread                                                      m_Worker;
};
