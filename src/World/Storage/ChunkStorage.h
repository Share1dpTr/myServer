#pragma once

#include "IChunkStorage.h"

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>

// 每个区块只保存被编辑过的格子，包括挖掉后留下的空气。
class ChunkStorage final : public IChunkStorage {
   public:
    explicit ChunkStorage(std::filesystem::path a_Directory);
    ~ChunkStorage() override;
    ChunkStorage(const ChunkStorage&)            = delete;
    ChunkStorage& operator=(const ChunkStorage&) = delete;

    void Apply(ChunkData& a_Chunk) const override;
    // 同一区块内的修改通过一次文件替换提交。
    void SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) override;

   private:
    using Edits = std::map<std::size_t, BlockType>;

    static std::pair<ChunkCoordinates, Edits> ReadChunkEdits(const std::filesystem::path& a_Path);

    std::filesystem::path                                                                    m_Directory;
    // 只在获取和发布已保存版本时加锁，不在锁内复制、重放或写文件。
    mutable std::mutex                                                                       m_Mutex;
    std::unordered_map<ChunkCoordinates, std::shared_ptr<const Edits>, ChunkCoordinatesHash> m_Chunks;
    std::shared_ptr<const Edits>                                                             Find(ChunkCoordinates a_Chunk) const;
    int                                                                                      m_LockFd = -1;
};
