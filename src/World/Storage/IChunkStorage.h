#pragma once

#include "../ChunkData.h"

#include <span>

enum class SaveMode { Synchronous, Asynchronous };

// 不同区块可并发 Apply、SaveBlocks 和 Forget。每个世界只有一个写线程。
class IChunkStorage {
   public:
    virtual ~IChunkStorage()                                                                         = default;
    virtual void Apply(ChunkData& a_Chunk) const                                                     = 0;
    virtual void SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) = 0;
    virtual void Forget(ChunkCoordinates) noexcept {}  // 已保存且闲置的区块被回收时调用。只释放缓存，不执行 I/O。
};
