#pragma once

#include "Storage/ChunkSaveQueue.h"

#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>

// 除 Flush 外，调用方在世界锁内操作驻留区块、快照、版本号和写入提交。
class ChunkManager {
   public:
    using Snapshot  = std::shared_ptr<const ChunkData>;
    using Generator = std::function<void(ChunkData&)>;
    using OnLoaded  = std::function<void(const ChunkData&, std::uint64_t)>;

    ChunkManager(Generator a_Generator, std::unique_ptr<IChunkStorage> a_Storage, OnLoaded a_OnLoaded, SaveMode a_Mode = SaveMode::Synchronous);

    struct StorageStats {
        std::size_t           DirtyChunks;
        ChunkSaveQueue::Stats Saves;
    };
    [[nodiscard]] StorageStats GetStorageStats() const {
        const auto Saves = m_Saves ? m_Saves->GetStats() : ChunkSaveQueue::Stats{};
        return {m_DirtyCount + Saves.PendingChunks, Saves};
    }
    [[nodiscard]] bool Flush() { return !m_Saves || m_Saves->Flush(); }

    [[nodiscard]] std::size_t Size() const { return m_Chunks.size(); }
    [[nodiscard]] std::size_t DirtyCount() const { return GetStorageStats().DirtyChunks; }
    void                      EnsureLoaded(ChunkCoordinates a_Chunk, std::unique_lock<std::mutex>& a_Lock, const std::atomic<std::uint64_t>& a_Age);
    [[nodiscard]] bool        Contains(ChunkCoordinates a_Chunk) const { return m_Chunks.contains(a_Chunk); }
    [[nodiscard]] Snapshot    GetSnapshot(ChunkCoordinates a_Chunk);
    [[nodiscard]] const ChunkData& Loaded(ChunkCoordinates a_Chunk) const;
    [[nodiscard]] bool             Commit(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits);
    void                           Touch(ChunkCoordinates a_Chunk, std::uint64_t a_Tick);
    void                           EvictIdle(std::uint64_t a_Tick, const std::function<bool(ChunkCoordinates)>& a_IsInUse);

   private:
    struct CachedChunk {
        std::shared_ptr<ChunkData> Data;
        std::uint64_t              LastUsedTick;  // 区块最后访问的Tick，用于回收区块时判断
        bool                       HasUnsavedEdits = false;
        bool                       Published       = false;
    };
    struct LoadState {
        std::condition_variable Ready;
        std::exception_ptr      Error;
        bool                    Done = false;
    };
    std::shared_ptr<ChunkData>                                                             Prepare(ChunkCoordinates a_Chunk);
    std::mutex                                                                             m_GeneratorMutex;
    std::unordered_map<ChunkCoordinates, std::shared_ptr<LoadState>, ChunkCoordinatesHash> m_Loading;  // 记录正在加载的区块

    Generator                                                               m_Generator;  // 区块生成函数
    std::unique_ptr<IChunkStorage>                                          m_Storage;    // 区块保存器
    std::unique_ptr<ChunkSaveQueue>                                         m_Saves;      // 区块保存队列，设置为 Asynchronous 模式启用
    OnLoaded                                                                m_OnLoaded;   // 区块加载完需要执行的回调函数，比如注册沙子和流体坐标
    std::uint64_t                                                           m_NextRevision = 1;
    std::size_t                                                             m_DirtyCount   = 0;
    std::unordered_map<ChunkCoordinates, CachedChunk, ChunkCoordinatesHash> m_Chunks;
};
