#include "SandSimulator.h"

#include <algorithm>
#include <array>
#include <utility>

namespace {
constexpr std::uint64_t StepTicks        = 4;
constexpr std::size_t   MaxChecksPerTick = 32;
}  // namespace

void SandSimulator::Schedule(ChunkCoordinates a_Chunk, int a_LocalX, int a_Y, int a_LocalZ, std::uint64_t a_Tick) {
    if (a_Y == ChunkData::MinY) { return; }
    const auto X = static_cast<std::int64_t>(a_Chunk.X) * ChunkCoordinates::Width + a_LocalX;
    const auto Z = static_cast<std::int64_t>(a_Chunk.Z) * ChunkCoordinates::Width + a_LocalZ;
    if (!std::in_range<std::int32_t>(X) || !std::in_range<std::int32_t>(Z)) { return; }

    const BlockPosition Position{static_cast<std::int32_t>(X), a_Y, static_cast<std::int32_t>(Z)};
    auto&               Pending = m_Pending[a_Chunk];
    if (!Pending.insert(Position).second) { return; }
    try {
        m_Checks.push_back({Position, a_Tick + StepTicks});
    } catch (...) {
        Pending.erase(Position);
        if (Pending.empty()) { m_Pending.erase(a_Chunk); }
        throw;
    }
}
// 初始化或恢复沙子物理模拟，遍历区块，将沙子加入待检查队列 `m_Pending`
void SandSimulator::OnChunkLoaded(const ChunkData& a_Chunk, std::uint64_t a_Tick) {
    // 在地形与存档合并完成后恢复模拟。没有沙子的区块段无需扫描方块。
    constexpr int Width = ChunkCoordinates::Width;
    for (std::size_t I = 0; I < ChunkData::SectionCount; ++I) {
        const auto& Section = a_Chunk.GetSection(I);
        if (!Section.Count(BlockType::Sand)) { continue; }
        for (int Index = 0; Index < static_cast<int>(ChunkData::BlocksPerSection); ++Index) {
            if (Section[Index] != BlockType::Sand) { continue; }
            const int Y = ChunkData::MinY + static_cast<int>(I) * Width + Index / (Width * Width);
            Schedule(a_Chunk.m_Coordinates, Index % Width, Y, Index / Width % Width, a_Tick);
        }
    }
}

void SandSimulator::OnBlockChanged(const ChunkData& a_Chunk, const ChunkData::BlockEdit& a_Edit, std::uint64_t a_Tick) {
    if (a_Edit.Block == BlockType::Sand) {
        Schedule(a_Chunk.m_Coordinates, a_Edit.LocalX, a_Edit.Y, a_Edit.LocalZ, a_Tick);
    } else if (a_Edit.Block == BlockType::Air && ChunkData::IsValidY(a_Edit.Y + 1) &&
               a_Chunk.GetBlock(a_Edit.LocalX, a_Edit.Y + 1, a_Edit.LocalZ) == BlockType::Sand) {
        Schedule(a_Chunk.m_Coordinates, a_Edit.LocalX, a_Edit.Y + 1, a_Edit.LocalZ, a_Tick);
    }
}

bool SandSimulator::HasPendingTasks(ChunkCoordinates a_Chunk) const {
    return m_Pending.contains(a_Chunk);
}

// 每 Tick 处理沙子掉落等物理事件
void SandSimulator::Tick(ISimulationContext& a_Context, std::uint64_t a_Tick) {
    std::array<BlockPosition, MaxChecksPerTick> Due;
    std::size_t                                 Count = 0;
    while (Count < Due.size() && !m_Checks.empty() && m_Checks.front().DueTick <= a_Tick) {
        const auto Position = m_Checks.front().Position;
        Due[Count++]        = Position;
        m_Checks.pop_front();
        const ChunkCoordinates Chunk{SplitBlockCoordinate(Position.X).Chunk, SplitBlockCoordinate(Position.Z).Chunk};
        auto&                  Pending = m_Pending.at(Chunk);
        Pending.erase(Position);
        if (Pending.empty()) { m_Pending.erase(Chunk); }
    }

    // 固定本刻的任务集合，同列从下往上处理；提交时产生的新任务留到后续 Tick。
    const auto Batch = std::span(Due).first(Count);
    std::ranges::sort(Batch);
    for (const auto Position : Batch) {
        const auto             X = SplitBlockCoordinate(Position.X);
        const auto             Z = SplitBlockCoordinate(Position.Z);
        const ChunkCoordinates Chunk{X.Chunk, Z.Chunk};
        const auto             Below = Position.Y - 1;
        if (a_Context.ReadBlock(Chunk, X.Local, Position.Y, Z.Local) != BlockType::Sand ||
            a_Context.ReadBlock(Chunk, X.Local, Below, Z.Local) != BlockType::Air) {
            continue;
        }

        const std::array Edits{ChunkData::BlockEdit{X.Local, Position.Y, Z.Local, BlockType::Air},
                               ChunkData::BlockEdit{X.Local, Below, Z.Local, BlockType::Sand}};
        if (!a_Context.Commit(Chunk, Edits)) { Schedule(Chunk, X.Local, Position.Y, Z.Local, a_Tick); }
    }
}
