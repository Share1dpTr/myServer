#include "ServerMetrics.h"

#include <algorithm>
#include <numeric>

std::optional<ServerMetrics::Report> ServerMetrics::RecordTick(Clock::time_point a_Scheduled,
                                                               Clock::time_point a_Started,
                                                               Clock::time_point a_Finished,
                                                               std::uint64_t     a_Skipped) {
    using Milliseconds = std::chrono::duration<double, std::milli>;
    m_DurationsMs.push_back(Milliseconds(a_Finished - a_Started).count());
    m_MaxStartDelayMs = std::max(m_MaxStartDelayMs, Milliseconds(a_Started - a_Scheduled).count());
    m_SkippedTicks += a_Skipped;
    const auto Elapsed = a_Finished - m_Start;
    if (Elapsed < ReportInterval) { return std::nullopt; }

    const auto   Count   = m_DurationsMs.size();
    const double Seconds = std::chrono::duration<double>(Elapsed).count();
    const double Mean    = std::accumulate(m_DurationsMs.begin(), m_DurationsMs.end(), 0.0) / Count;
    // 20 TPS 下每个窗口约 200 个样本。最近秩 P99 的下标为 ceil(0.99 * N) - 1。
    std::ranges::sort(m_DurationsMs);
    const double P99 = m_DurationsMs[Count - Count / 100 - 1];
    const Report Result{Seconds, Count, Count / Seconds, Mean, P99, m_DurationsMs.back(), m_MaxStartDelayMs, m_SkippedTicks, m_CompletedJobs};

    m_Start = a_Finished;
    m_DurationsMs.clear();
    m_MaxStartDelayMs = 0;
    m_SkippedTicks    = 0;
    m_CompletedJobs   = 0;
    return Result;
}
