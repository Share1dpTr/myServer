#include "ChunkBatchScheduler.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr auto   TickDuration          = std::chrono::milliseconds(50);
constexpr double MinChunksPerTick      = 0.01;
constexpr auto   AcknowledgmentTimeout = std::chrono::seconds(30);
}  // namespace

void ChunkBatchScheduler::SetPendingChunks(std::vector<ChunkCoordinates> a_Chunks) {
    m_PendingChunks = std::move(a_Chunks);
}

std::optional<ChunkBatchScheduler::BatchFeedback> ChunkBatchScheduler::Acknowledge(float a_DesiredChunksPerTick, Clock::time_point a_ReceivedAt) {
    if (m_FinishedAt == std::nullopt) { return std::nullopt; }  // 没有待确认批次时忽略反馈

    m_DesiredChunksPerTick = std::clamp(static_cast<double>(a_DesiredChunksPerTick), MinChunksPerTick, MaxChunksPerTick);
    const auto FinishedAt  = *m_FinishedAt;
    m_FinishedAt.reset();
    return BatchFeedback{m_ChunkCount, m_Preparation, FinishedAt - m_LastBatchStartedAt - m_Preparation, a_ReceivedAt - FinishedAt,
                         m_DesiredChunksPerTick};
}

ChunkBatchScheduler::Clock::time_point ChunkBatchScheduler::AcknowledgmentDeadline() const {
    return m_FinishedAt ? *m_FinishedAt + AcknowledgmentTimeout : Clock::time_point::max();
}

int ChunkBatchScheduler::TicksUntilBatch() const {
    // 攒够一个区块预算所需的Tick数，至少一个Tick
    return std::max(1, static_cast<int>(std::ceil((1.0 - m_FractionalQuota) / m_DesiredChunksPerTick)));
}

double ChunkBatchScheduler::BatchQuota() const {
    return std::max(1.0, m_FractionalQuota + TicksUntilBatch() * m_DesiredChunksPerTick);
}

ChunkBatchScheduler::Clock::time_point ChunkBatchScheduler::NextBatchTime() const {
    if (m_PendingChunks.empty() || m_BatchInProgress || m_FinishedAt) { return Clock::time_point::max(); }
    if (m_LastBatchStartedAt == Clock::time_point::min() /*尚未发送过 */) { return m_LastBatchStartedAt; }
    return m_LastBatchStartedAt + TicksUntilBatch() * TickDuration;
}

std::span<const ChunkCoordinates> ChunkBatchScheduler::DueBatch(Clock::time_point a_Now) const {
    if (a_Now < NextBatchTime()) { return {}; }

    const auto Count = std::min(m_PendingChunks.size(), static_cast<std::size_t>(BatchQuota()));

    return std::span<const ChunkCoordinates>(m_PendingChunks).first(Count);
}

void ChunkBatchScheduler::BeginBatch(std::size_t a_ChunkCount, Clock::time_point a_StartedAt, Clock::duration a_Preparation) {
    // 只保留小数预算，避免客户端迟确认后服务端一次补发大量区块。
    const auto Quota  = BatchQuota();
    m_FractionalQuota = Quota - std::floor(Quota);
    m_PendingChunks.erase(m_PendingChunks.begin(), m_PendingChunks.begin() + static_cast<std::ptrdiff_t>(a_ChunkCount));
    m_LastBatchStartedAt = a_StartedAt;
    m_ChunkCount         = a_ChunkCount;
    m_Preparation        = a_Preparation;
    m_BatchInProgress    = true;
}

void ChunkBatchScheduler::FinishBatch(Clock::time_point a_FinishedAt) {
    m_BatchInProgress = false;
    m_FinishedAt      = a_FinishedAt;
}
