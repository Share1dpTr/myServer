#include "ChunkView.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

std::optional<ChunkCoordinates> ChunkView::Center() const {
    return m_Center;
}

bool ChunkView::HasSentChunk(ChunkCoordinates a_Chunk) const {
    return m_SentInView.contains(a_Chunk);
}

std::vector<ChunkCoordinates> ChunkView::MoveCenter(ChunkCoordinates a_Center) {
    constexpr auto                ChunkDiameter = ViewDistance * 2 + 1;
    std::vector<ChunkCoordinates> UnloadedChunks;
    std::erase_if(m_SentChunks, [&](const auto& Chunk) {
        const auto OffsetX = static_cast<std::int64_t>(Chunk.X) - a_Center.X;
        const auto OffsetZ = static_cast<std::int64_t>(Chunk.Z) - a_Center.Z;

        if ((std::abs(OffsetX) <= ViewDistance) && (std::abs(OffsetZ) <= ViewDistance)) { return false; }

        UnloadedChunks.push_back(Chunk);
        m_SentInView.erase(Chunk);
        return true;
    });

    std::vector<ChunkCoordinates> PendingChunks;
    PendingChunks.reserve(ChunkDiameter * ChunkDiameter - m_SentChunks.size());

    const auto QueueIfUnsent = [&](std::int32_t a_OffsetX, std::int32_t a_OffsetZ) {
        const auto Chunk = a_Center + ChunkCoordinates{a_OffsetX, a_OffsetZ};
        if (!HasSentChunk(Chunk)) { PendingChunks.push_back(Chunk); }
    };

    // 从中心向外，每圈只遍历方形边界。同一圈按 Z、X 的顺序加入队列。
    QueueIfUnsent(0, 0);
    for (std::int32_t Radius = 1; Radius <= ViewDistance; ++Radius) {
        for (std::int32_t X = -Radius; X <= Radius; ++X) { QueueIfUnsent(X, -Radius); }
        for (std::int32_t Z = -Radius + 1; Z < Radius; ++Z) { QueueIfUnsent(-Radius, Z), QueueIfUnsent(Radius, Z); }
        for (std::int32_t X = -Radius; X <= Radius; ++X) { QueueIfUnsent(X, Radius); }
    }

    m_Batches.SetPendingChunks(std::move(PendingChunks));
    m_Center = a_Center;
    return UnloadedChunks;
}

std::optional<ChunkBatchScheduler::BatchFeedback> ChunkView::AcknowledgeBatch(float a_DesiredChunksPerTick) {
    return m_Batches.Acknowledge(a_DesiredChunksPerTick);
}

ChunkView::Clock::time_point ChunkView::AcknowledgmentDeadline() const {
    return m_Batches.AcknowledgmentDeadline();
}

ChunkView::Clock::time_point ChunkView::NextBatchTime() const {
    return m_Batches.NextBatchTime();
}

std::span<const ChunkCoordinates> ChunkView::DueBatch(Clock::time_point a_Now) const {
    return m_Batches.DueBatch(a_Now);
}

void ChunkView::BeginBatch(std::span<const ChunkCoordinates> a_Chunks, Clock::time_point a_StartedAt) {
    m_SentChunks.insert(m_SentChunks.end(), a_Chunks.begin(), a_Chunks.end());
    m_SentInView.insert(a_Chunks.begin(), a_Chunks.end());
    m_Batches.BeginBatch(a_Chunks.size(), a_StartedAt, Clock::now() - a_StartedAt);
}

void ChunkView::FinishBatch(Clock::time_point a_FinishedAt) {
    m_Batches.FinishBatch(a_FinishedAt);
}
