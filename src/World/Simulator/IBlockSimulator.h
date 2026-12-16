#pragma once

#include "../ChunkData.h"

#include <cstddef>
#include <cstdint>
#include <span>

// 模拟环境接口，为模拟器提供读取方块、提交方块修改的能力，避免模拟器直接依赖整个 World。
class ISimulationContext {
   public:
    virtual ~ISimulationContext() = default;

    virtual BlockType          ReadBlock(ChunkCoordinates a_Chunk, int a_LocalX, int a_Y, int a_LocalZ) const  = 0;
    // 仅提交已加载区块内的有效局部坐标。同一区块的修改作为一批提交。
    // 成功时在返回前同步分发 OnBlockChanged；失败时不改变世界，模拟器可重新调度。
    [[nodiscard]] virtual bool Commit(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) = 0;
};

// 方块模拟器接口，规定所有模拟器需要实现的行为，例如 Tick、响应方块变化、查询待处理任务。
class IBlockSimulator {
   public:
    virtual ~IBlockSimulator() = default;

    virtual void               OnChunkLoaded(const ChunkData& a_Chunk, std::uint64_t a_Tick)                                      = 0;
    virtual void               OnBlockChanged(const ChunkData& a_Chunk, const ChunkData::BlockEdit& a_Edit, std::uint64_t a_Tick) = 0;
    virtual void               Tick(ISimulationContext& a_Context, std::uint64_t a_Tick)                                          = 0;
    [[nodiscard]] virtual bool HasPendingTasks(ChunkCoordinates a_Chunk) const                                                    = 0;
    [[nodiscard]] virtual std::size_t PendingTaskCount() const = 0;
};
