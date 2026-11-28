#pragma once

#include "ChunkData.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>

/** @brief 保存所有连接共享的内存区块，按需生成缺失的区块。 */
class World {
   public:
    /** @brief 获取指定区块的一致快照，可在锁释放后独立使用。 */
    [[nodiscard]] ChunkData GetChunkSnapshot(ChunkCoordinates a_Coordinates);

    /**
     * @brief 读取指定世界方块坐标上的方块，必要时生成所在区块。
     * @return Y 超出世界高度时返回 std::nullopt，否则返回方块类型。
     */
    [[nodiscard]] std::optional<BlockType> GetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z);

    /**
     * @brief 写入指定世界方块坐标上的方块，必要时生成所在区块。
     * @return Y 超出世界高度时返回 false，否则返回 true。
     */
    [[nodiscard]] bool SetBlock(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z, BlockType a_Block);

   private:
    struct ChunkCoordinatesHash {
        std::size_t operator()(ChunkCoordinates a_Coordinates) const noexcept;
    };

    /** @pre 调用方必须持有 m_Mutex，并在释放锁前用完返回的引用。 */
    ChunkData& GetOrGenerateChunk(ChunkCoordinates a_Coordinates);

    std::mutex                                                            m_Mutex;
    std::unordered_map<ChunkCoordinates, ChunkData, ChunkCoordinatesHash> m_Chunks;
};
