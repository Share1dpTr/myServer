#pragma once

#include "../World/ChunkCoordinates.h"
#include "ChunkBatchScheduler.h"

#include <cstdint>
#include <optional>
#include <span>
#include <unordered_set>
#include <vector>

/** @brief 管理单个连接的视区中心、已发送区块和待发批次。 */
class ChunkView {
   public:
    using Clock = ChunkBatchScheduler::Clock;

    static constexpr std::int32_t ViewDistance = 8;  // 视区在每个水平方向延伸的区块数。

    [[nodiscard]] std::optional<ChunkCoordinates> Center() const;

    /**
     * @brief 从发送区块表 `m_SentInView` 检查是否已经发给客户端并且还在视区内
     */
    [[nodiscard]] bool HasSentChunk(ChunkCoordinates a_Chunk) const;

    /**
     * @brief 更新视区，保留仍在范围内的已发区块，并从新中心向外逐圈重建待发队列 `m_Batches.m_PendingChunks`
     * @return 离开视区后，按原发送顺序排列的待卸载区块
     */
    [[nodiscard]] std::vector<ChunkCoordinates> MoveCenter(ChunkCoordinates a_Center);

    /**
     * @brief 确认上一批区块，并更新后续发送速率。没有待确认批次时忽略反馈。
     * @param[in] a_DesiredChunksPerTick 客户端期望每游戏刻接收的区块数，可以是小数。
     * @pre 调用方已校验速率为有限正数。
     */
    std::optional<ChunkBatchScheduler::BatchFeedback> AcknowledgeBatch(float a_DesiredChunksPerTick);

    [[nodiscard]] Clock::time_point AcknowledgmentDeadline() const;

    /**
     * @brief 查询下一批最早可以发送的时间。
     * @return 队列为空、批次发送中或等待确认时返回 Clock::time_point::max()，首批可立即发送时返回 Clock::time_point::min()。
     */
    [[nodiscard]] Clock::time_point NextBatchTime() const;

    /**
     * @brief 按发送预算从待发送区块队列 `m_Batches.m_PendingChunks` 选出可立即发送的区块，当时间 `a_Now` 早于下一次可发送时间时返回空区块
     * @param[in] a_Now 当前单调时钟时间。
     * @return 指向待发送区块的只读视图。
     * @note 请在替换队列或调用 `BeginBatch` 前用完视图。
     */
    [[nodiscard]] std::span<const ChunkCoordinates> DueBatch(Clock::time_point a_Now) const;

    /**
     * @brief 将待发送区块移动到已发送区块
     * @param[in] a_Chunks 本批选中的区块，按发送顺序排列。
     * @param[in] a_StartedAt 开始准备本批的单调时钟时间，用于计算下一批最早可发送的时间。
     */
    void BeginBatch(std::span<const ChunkCoordinates> a_Chunks, Clock::time_point a_StartedAt);

    /**
     * @brief 结束当前批次的发送，开始等待客户端确认。
     * @param[in] a_FinishedAt 批次结束帧完整写入套接字时的单调时钟时间，用于计算下一批超时时间。
     * @note 结束帧仅入队时不要调用；收到本批确认前不会调度下一批。
     */
    void FinishBatch(Clock::time_point a_FinishedAt);

   private:
    std::optional<ChunkCoordinates>                            m_Center;
    std::vector<ChunkCoordinates>                              m_SentChunks;  // 已发送区块
    std::unordered_set<ChunkCoordinates, ChunkCoordinatesHash> m_SentInView;  // 已发送区块表，便于快速查找
    ChunkBatchScheduler                                        m_Batches;     // 区块调度器，包含待发送队列
};
