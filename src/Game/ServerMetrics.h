#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// 仅游戏线程写入。以实际完成时间划分不重叠的窗口，不把等待下一刻的时间计入 MSPT。
class ServerMetrics {
   public:
    using Clock                          = std::chrono::steady_clock;
    static constexpr auto ReportInterval = std::chrono::seconds(10);

    struct Report {
        double        Seconds;
        std::size_t   Ticks;
        double        Tps;
        double        AverageMspt;
        double        P99Mspt;
        double        MaxMspt;
        double        MaxStartDelayMs;
        std::uint64_t SkippedTicks;
        std::size_t   CompletedJobs;
    };

    explicit ServerMetrics(Clock::time_point a_Start) : m_Start(a_Start) {}
    void                                RecordJob() { ++m_CompletedJobs; }
    [[nodiscard]] std::optional<Report> RecordTick(Clock::time_point a_Scheduled,
                                                   Clock::time_point a_Started,
                                                   Clock::time_point a_Finished,
                                                   std::uint64_t     a_Skipped);

   private:
    Clock::time_point   m_Start;
    std::vector<double> m_DurationsMs;
    double              m_MaxStartDelayMs = 0;
    std::uint64_t       m_SkippedTicks    = 0;
    std::size_t         m_CompletedJobs   = 0;
};
