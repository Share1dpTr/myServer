#pragma once

#include "../ChunkData.h"

#include <span>

class IChunkStorage {
   public:
    virtual ~IChunkStorage()                                                                         = default;
    virtual void Apply(ChunkData& a_Chunk) const                                                     = 0;
    virtual void SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) = 0;
};
