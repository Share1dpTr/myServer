#pragma once

#include "../ChunkData.h"

#include <filesystem>
#include <functional>
#include <map>
#include <span>
#include <unordered_map>
#include <utility>

// 每个区块只保存被编辑过的格子，包括挖掉后留下的空气。
class ChunkStorage {
   public:
    explicit ChunkStorage(std::filesystem::path a_Directory);
    ~ChunkStorage();
    ChunkStorage(const ChunkStorage&)            = delete;
    ChunkStorage& operator=(const ChunkStorage&) = delete;

    void Apply(ChunkData& a_Chunk, const std::function<void(const ChunkData::BlockEdit&)>& a_OnEdit) const;
    // 同一区块内的修改通过一次文件替换提交。
    void SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits);

   private:
    using Edits = std::map<std::size_t, BlockType>;

    static std::pair<ChunkCoordinates, Edits> ReadChunkEdits(const std::filesystem::path& a_Path);

    std::filesystem::path                                             m_Directory;
    std::unordered_map<ChunkCoordinates, Edits, ChunkCoordinatesHash> m_Chunks;
    int                                                               m_LockFd = -1;
};
