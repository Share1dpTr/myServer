#include "ChunkView.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

std::optional<ChunkCoordinates> ChunkView::Center() const {
    return m_Center;
}

bool ChunkView::HasSentChunk(ChunkCoordinates a_Chunk) const {
    return std::ranges::find(m_SentChunks, a_Chunk) != m_SentChunks.end();
}

std::vector<ChunkCoordinates> ChunkView::MoveCenter(ChunkCoordinates a_Center) {
    std::vector<ChunkCoordinates> UnloadedChunks;

    std::erase_if(m_SentChunks, [&](const auto& Chunk) {
        const auto OffsetX = std::int64_t{Chunk.X} - a_Center.X;
        const auto OffsetZ = std::int64_t{Chunk.Z} - a_Center.Z;

        if ((std::abs(OffsetX) <= ViewDistance) && (std::abs(OffsetZ) <= ViewDistance)) { return false; }

        UnloadedChunks.push_back(Chunk);
        return true;
    });

    constexpr auto                ChunkDiameter = ViewDistance * 2 + 1;
    std::vector<ChunkCoordinates> PendingChunks;
    PendingChunks.reserve(ChunkDiameter * ChunkDiameter - m_SentChunks.size());

    // 中心优先，其余区块按 Z、X 顺序发送。
    if (!HasSentChunk(a_Center)) { PendingChunks.push_back(a_Center); }

    for (std::int32_t OffsetZ = -ViewDistance; OffsetZ <= ViewDistance; ++OffsetZ) {
        for (std::int32_t OffsetX = -ViewDistance; OffsetX <= ViewDistance; ++OffsetX) {
            const ChunkCoordinates Chunk{a_Center.X + OffsetX, a_Center.Z + OffsetZ};

            if ((Chunk == a_Center) || HasSentChunk(Chunk)) { continue; }
            PendingChunks.push_back(Chunk);
        }
    }

    m_Batches.SetPendingChunks(std::move(PendingChunks));
    m_Center = a_Center;
    return UnloadedChunks;
}

void ChunkView::AcknowledgeBatch(float a_DesiredChunksPerTick) {
    m_Batches.Acknowledge(a_DesiredChunksPerTick);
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

void ChunkView::MarkBatchSent(std::span<const ChunkCoordinates> a_Chunks, Clock::time_point a_StartedAt, Clock::time_point a_FinishedAt) {
    m_SentChunks.insert(m_SentChunks.end(), a_Chunks.begin(), a_Chunks.end());
    m_Batches.MarkBatchSent(a_Chunks.size(), a_StartedAt, a_FinishedAt);
}
