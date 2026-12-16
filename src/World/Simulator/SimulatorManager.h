#pragma once

#include "IBlockSimulator.h"

#include <memory>
#include <vector>

// 方块物理模拟器管理器
//
//  初始化时注册，运行期间由世界锁串行调度。
class SimulatorManager {
   public:
    static SimulatorManager Defaults();
    void                    Register(std::unique_ptr<IBlockSimulator> a_Simulator);

    void               OnChunkLoaded(const ChunkData& a_Chunk, std::uint64_t a_Tick);
    void               OnBlockChanged(const ChunkData& a_Chunk, const ChunkData::BlockEdit& a_Edit, std::uint64_t a_Tick);
    void               Tick(ISimulationContext& a_Context, std::uint64_t a_Tick);
    [[nodiscard]] bool HasPendingTasks(ChunkCoordinates a_Chunk) const;
    [[nodiscard]] std::size_t PendingTaskCount() const;

   private:
    std::vector<std::unique_ptr<IBlockSimulator>> m_Simulators;  // 存放所有已注册的方块物理模拟器，如沙子，水等
};
