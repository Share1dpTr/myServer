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

void ChunkBatchScheduler::Acknowledge(float a_DesiredChunksPerTick) {
    if (m_AcknowledgmentDeadline == std::nullopt) { return; }

    m_DesiredChunksPerTick = std::clamp(static_cast<double>(a_DesiredChunksPerTick), MinChunksPerTick, MaxChunksPerTick);
    m_AcknowledgmentDeadline.reset();
}

ChunkBatchScheduler::Clock::time_point ChunkBatchScheduler::AcknowledgmentDeadline() const {
    return m_AcknowledgmentDeadline.value_or(Clock::time_point::max());
}

int ChunkBatchScheduler::TicksUntilBatch() const {
    // 攒够一个区块预算所需的Tick数，至少一个Tick
    return std::max(1, static_cast<int>(std::ceil((1.0 - m_FractionalQuota) / m_DesiredChunksPerTick)));
}

double ChunkBatchScheduler::BatchQuota() const {
    return std::max(1.0, m_FractionalQuota + TicksUntilBatch() * m_DesiredChunksPerTick);
}

ChunkBatchScheduler::Clock::time_point ChunkBatchScheduler::NextBatchTime() const {
    if (m_PendingChunks.empty() || m_BatchInProgress || m_AcknowledgmentDeadline) { return Clock::time_point::max(); }
    if (m_LastBatchStartedAt == Clock::time_point::min() /*尚未发送过 */) { return m_LastBatchStartedAt; }
    return m_LastBatchStartedAt + TicksUntilBatch() * TickDuration;
}

std::span<const ChunkCoordinates> ChunkBatchScheduler::DueBatch(Clock::time_point a_Now) const {
    if (a_Now < NextBatchTime()) { return {}; }

    const auto Count = std::min(m_PendingChunks.size(), static_cast<std::size_t>(BatchQuota()));

    return std::span<const ChunkCoordinates>(m_PendingChunks).first(Count);
}

void ChunkBatchScheduler::BeginBatch(std::size_t a_ChunkCount, Clock::time_point a_StartedAt) {
    // 只保留小数预算，避免客户端迟确认后服务端一次补发大量区块。
    const auto Quota  = BatchQuota();
    m_FractionalQuota = Quota - std::floor(Quota);
    m_PendingChunks.erase(m_PendingChunks.begin(), m_PendingChunks.begin() + static_cast<std::ptrdiff_t>(a_ChunkCount));
    m_LastBatchStartedAt = a_StartedAt;
    m_BatchInProgress    = true;
}

void ChunkBatchScheduler::FinishBatch(Clock::time_point a_FinishedAt) {
    m_BatchInProgress        = false;
    m_AcknowledgmentDeadline = a_FinishedAt + AcknowledgmentTimeout;
}
