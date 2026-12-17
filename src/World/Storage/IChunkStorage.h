#pragma once

#include "../ChunkData.h"

#include <span>

enum class SaveMode { Synchronous, Asynchronous };

// 异步模式下，单个写线程调用 SaveBlocks，其他区块的 Apply 可以与它并发。
class IChunkStorage {
   public:
    virtual ~IChunkStorage()                                                                         = default;
    virtual void Apply(ChunkData& a_Chunk) const                                                     = 0;
    virtual void SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) = 0;
};
