#pragma once

#include "../BlockPosition.h"
#include "IBlockSimulator.h"

#include <deque>
#include <unordered_map>
#include <unordered_set>

class SandSimulator final : public IBlockSimulator {
   public:
    void               OnChunkLoaded(const ChunkData& a_Chunk, std::uint64_t a_Tick) override;
    void               OnBlockChanged(const ChunkData& a_Chunk, const ChunkData::BlockEdit& a_Edit, std::uint64_t a_Tick) override;
    void               Tick(ISimulationContext& a_Context, std::uint64_t a_Tick) override;
    [[nodiscard]] bool HasPendingTasks(ChunkCoordinates a_Chunk) const override;
    [[nodiscard]] std::size_t PendingTaskCount() const override { return m_Checks.size(); }

   private:
    struct Check {
        BlockPosition Position;
        std::uint64_t DueTick;
    };

    void Schedule(ChunkCoordinates a_Chunk, int a_LocalX, int a_Y, int a_LocalZ, std::uint64_t a_Tick);

    std::deque<Check> m_Checks;
    // 按区块去重，同时支持常数时间查询区块是否仍有待处理的任务。
    using Positions = std::unordered_set<BlockPosition, BlockPositionHash>;
    std::unordered_map<ChunkCoordinates, Positions, ChunkCoordinatesHash> m_Pending;  // 登记需要处理的沙子坐标
};
