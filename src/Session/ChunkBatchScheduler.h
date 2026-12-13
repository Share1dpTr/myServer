#pragma once

#include "../World/ChunkCoordinates.h"

#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

class ChunkBatchScheduler {
   public:
    using Clock = std::chrono::steady_clock;

    struct BatchFeedback {
        std::size_t     ChunkCount;
        Clock::duration Preparation;
        Clock::duration Write;
        Clock::duration AckWait;
        double          AppliedChunksPerTick;
    };

    /**
     * @brief 用当前视区中尚未发送的区块替换待发队列 `m_PendingChunks`
     * @param[in] a_Chunks 待发送的区块坐标，按发送优先级从高到低排列。
     */
    void SetPendingChunks(std::vector<ChunkCoordinates> a_Chunks);

    /**
     * @brief 确认上一批并更新后续发送速率。没有待确认批次时忽略反馈。
     * @param[in] a_DesiredChunksPerTick 客户端期望每游戏刻接收的区块数，可以是小数。
     * @param[in] a_ReceivedAt 收到反馈的时间。
     * @return 本次确认的批次统计；提前或重复的反馈返回空值。
     * @pre 调用方已校验速率为有限正数。调度器会将其限制在允许的速率范围内。
     */
    std::optional<BatchFeedback> Acknowledge(float a_DesiredChunksPerTick, Clock::time_point a_ReceivedAt = Clock::now());

    /**
     * @brief 查询当前批次的确认截止时间。
     * @return 有待确认批次时返回其截止时间，否则返回 Clock::time_point::max()。
     */
    Clock::time_point AcknowledgmentDeadline() const;

    /**
     * @brief 查询下一批最早可以发送的时间。
     * @return 队列为空、批次发送中或等待确认时返回 Clock::time_point::max()，首批可立即发送时返回 Clock::time_point::min()。
     */
    Clock::time_point NextBatchTime() const;

    /**
     * @brief 按发送预算从待发送区块队列 `m_PendingChunks`选出可立即发送的区块，当时间 `a_Now` 早于下一次可发送时间时返回空区块
     * @param[in] a_Now 当前单调时钟时间。
     * @return 指向待发送区块的只读视图。
     * @note 请在替换队列或调用 `BeginBatch` 前用完视图。
     */
    std::span<const ChunkCoordinates> DueBatch(Clock::time_point a_Now) const;

    /**
     * @brief 取走本批区块并保留小数预算；批次写完前不调度下一批。
     * @param[in] a_ChunkCount 本批实际发送的区块数，必须为正且不超过 DueBatch 给出的数量。
     * @param[in] a_StartedAt 开始准备本批的时间，仍以此为基准调度下一批。
     * @param[in] a_Preparation 从开始准备到整批入队的耗时。
     */
    void BeginBatch(std::size_t a_ChunkCount, Clock::time_point a_StartedAt, Clock::duration a_Preparation = {});

    // 批次结束帧完整写入 socket 后才开始等待确认。
    void FinishBatch(Clock::time_point a_FinishedAt);

   private:
    /**
     * @brief 根据上一批留下的小数预算和当前速率，计算攒够一个区块预算所需的刻数。
     * @return 从上一批开始发送算起所需的游Tick数，最少为 1 Tick。
     */
    int TicksUntilBatch() const;

    /**
     * @brief 将等待期间积累的预算加到上一批留下的小数预算上。
     * @return 本批的区块预算，至少为 1。整数部分用于选取待发区块，小数部分留给下一批。
     */
    double BatchQuota() const;

    static constexpr double MaxChunksPerTick = 17.0f * 17.0f;  // 每刻发送速率的上限，也是首批使用的默认速率。

    std::vector<ChunkCoordinates>    m_PendingChunks;                                    // 待发送的区块坐标，队首优先发送。
    Clock::time_point                m_LastBatchStartedAt   = Clock::time_point::min();  // 上一批开始发送的时间，最小值表示尚未发送过。
    double                           m_DesiredChunksPerTick = MaxChunksPerTick;          // 当前采用的发送速率，单位为区块数每Tick。
    double                           m_FractionalQuota      = 0.0;                       // 上一批预算的小数部分，留给下一批累积。
    bool                             m_BatchInProgress      = false;                     // 当前区块批次是否已经进入出站队列，但尚未完整写入 Socket。
    std::size_t                      m_ChunkCount           = 0;
    Clock::duration                  m_Preparation{};  // 当前区块批次从开始准备到完成入队所花费的时间。
    std::optional<Clock::time_point> m_FinishedAt;     // 结束帧完整写入后的时刻，收到确认后清空
};
