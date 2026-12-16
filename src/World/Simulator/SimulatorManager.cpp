#include "SimulatorManager.h"
#include "SandSimulator.h"

#include <stdexcept>
#include <utility>

SimulatorManager SimulatorManager::Defaults() {
    SimulatorManager Manager;
    Manager.Register(std::make_unique<SandSimulator>());
    return Manager;
}

void SimulatorManager::Register(std::unique_ptr<IBlockSimulator> a_Simulator) {
    if (a_Simulator == nullptr) { throw std::invalid_argument("Null block simulator"); }
    m_Simulators.push_back(std::move(a_Simulator));
}

// 区块加载完成后执行所有订阅的 `IBlockSimulator` 模拟事件，比如将区块`a_Chunk`内的沙子注册到待检查队列中
void SimulatorManager::OnChunkLoaded(const ChunkData& a_Chunk, std::uint64_t a_Tick) {
    for (auto& Simulator : m_Simulators) { Simulator->OnChunkLoaded(a_Chunk, a_Tick); }
}

// 某个方块修改后 通知物理模拟事件更新
void SimulatorManager::OnBlockChanged(const ChunkData& a_Chunk, const ChunkData::BlockEdit& a_Edit, std::uint64_t a_Tick) {
    for (auto& Simulator : m_Simulators) { Simulator->OnBlockChanged(a_Chunk, a_Edit, a_Tick); }
}

// 每轮Tick执行的物理事件
void SimulatorManager::Tick(ISimulationContext& a_Context, std::uint64_t a_Tick) {
    for (auto& Simulator : m_Simulators) { Simulator->Tick(a_Context, a_Tick); }
}

// 检查该区块内是否有待检查的物理事件
bool SimulatorManager::HasPendingTasks(ChunkCoordinates a_Chunk) const {
    for (const auto& Simulator : m_Simulators) {
        if (Simulator->HasPendingTasks(a_Chunk)) { return true; }
    }
    return false;
}

std::size_t SimulatorManager::PendingTaskCount() const {
    std::size_t Count = 0;
    for (const auto& Simulator : m_Simulators) { Count += Simulator->PendingTaskCount(); }
    return Count;
}
