#pragma once

#include "../Game/GameLoop.h"
#include "../Game/PlayerRegistry.h"
#include "../World/BlockPosition.h"
#include "ChunkView.h"
#include "PlayOutbox.h"
#include "PlayerReplication.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

class World;
class BlockUpdateSubscription;

// 一次 Play 会话。调用方在会话存活期间持有套接字、世界和玩家注册表。
class PlaySession {
   public:
    PlaySession(int a_Socket, World& a_World, PlayerRegistry& a_Players, GameLoop& a_Game, PlayerProfile a_Profile);
    ~PlaySession();

    PlaySession(const PlaySession&)            = delete;
    PlaySession& operator=(const PlaySession&) = delete;

    void Run();

   private:
    class PlayWakeup;

    // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间。
    struct KeepAliveState {
        using Clock = std::chrono::steady_clock;

        Clock::time_point            Deadline;   // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间
        std::optional<std::uint64_t> PendingId;  // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间
    };

    // 记录当前区块批次发送进度
    struct PendingChunkBatch {
        std::vector<ChunkCoordinates> Chunks;           // 本批要发送的区块坐标，按发送顺序排列。
        std::size_t                   NextToQueue = 0;  // 下一个要序列化并入队的区块下标。
        std::size_t                   Written     = 0;  // 已经完整写入 socket 的区块数。
    };

    bool SendPlayInitialization();

    /**
     * @brief 将客户端的区块视区移动到新中心，并同步离开视区的区块。
     *
     * 首先向客户端发送新的视区中心，然后由 `ChunkView::MoveCenter` 对区块调度器 `.m_Batches` 构建发送队列 `.m_PendingChunks`：
     *
     * - 保留仍在新视区内的已发送区块；
     *
     * - 收集并移除离开视区的已发送区块；
     *
     * - 按中心向外圈的顺序，将新进入视区且尚未发送的区块加入待发队列。
     *
     * 对每个离开视区的区块，本函数会：
     *
     * - 从 `m_BlockUpdates` 和 `m_World` 的订阅映射中注销当前连接 (映射)；
     *
     * - 删除订阅缓冲 `m_BlockUpdates.m_Pending` 中属于这些区块的待发送方块更新；
     *
     * - 向客户端发送区块卸载包。
     *
     * 如果发生了区块卸载，下一轮玩家同步将按新的已发送区块范围重新计算可见性。
     *
     * @param a_Center 客户端新的区块中心坐标。
     * @return 视区中心包和所有区块卸载包均成功入队时返回 true；任一发送失败时
     *         返回 false，调用方应结束当前连接。
     * @note 本函数不会向新区块登记方块更新订阅，也不会添加方块事件；这些操作
     *       在后续 `QueueChunkBatchSlice` 获取区块快照时完成。
     */
    bool UpdateChunkView(ChunkCoordinates a_Center);

    bool BeginChunkBatch(ChunkView::Clock::time_point a_StartedAt);
    bool QueueChunkBatchSlice();
    bool FlushPlayOutput();

    /**
     * @brief  从订阅者`m_BlockUpdates` 的待更新方块事件的缓冲 `.m_Pending` 中取出待发送的事件，然后向客户端发送更新后的方块
     *
     */
    bool SendPendingBlockUpdates();
    bool IsPlayerReady() const;
    bool HasSentBlockChunk(BlockPosition a_Position) const;
    bool SubmitGameCommand(GameLoop::Command a_Command);
    bool CompleteGameCommand();

    struct DeferredPacket {
        std::uint32_t             Id;
        std::vector<std::uint8_t> Payload;
    };
    bool ReceivePlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);

    // Play 包处理函数返回 false 时结束连接。

    bool HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload);
    bool HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);
    bool HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload);  // 向客户端发送区块完成后，处理向服务端回送的期望发送速率
    bool HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload);  // 更新玩家位置`m_Pose`
    bool HandlePlayerAction(std::span<const std::uint8_t> a_Payload);
    bool HandlePickItemFromBlock(std::span<const std::uint8_t> a_Payload);

    bool HandleSetCarriedItem(std::span<const std::uint8_t> a_Payload);
    bool HandleSetCreativeSlot(std::span<const std::uint8_t> a_Payload);
    bool HandleUseItemOn(std::span<const std::uint8_t> a_Payload);
    bool DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload);

    bool CheckPlayReadDeadlines(std::chrono::steady_clock::time_point a_Now, std::chrono::steady_clock::time_point a_PacketDeadline) const;

    bool QueueDuePlayPackets(std::chrono::steady_clock::time_point a_Now, KeepAliveState& a_KeepAlive);

    std::chrono::steady_clock::time_point NextPlayWakeTime(std::chrono::steady_clock::time_point a_PacketDeadline,
                                                           const KeepAliveState&                 a_KeepAlive) const;
    void                                  RunPlayLoop();

    int                                      m_Socket;
    World&                                   m_World;
    PlayerRegistry&                          m_Players;
    GameLoop&                                m_Game;
    std::string                              m_Username;
    std::optional<std::int32_t>              m_EntityId;  // 实体ID，每次进游戏都会分配
    std::shared_ptr<PlayWakeup>              m_Wakeup;
    std::shared_ptr<BlockUpdateSubscription> m_BlockUpdates;  // 订阅者,对`m_World`订阅更新，存有待更新的方块事件
    bool                                     m_PlayerLoaded = false;
    PlayerPose                               m_Pose;               // 最近的游戏线程结果，用于解码部分移动包。
    std::optional<std::uint32_t>             m_PendingTeleportId;  // 等待客户端确认的传送 ID。
    ChunkView                                m_View;               // 已发送区块和待发批次

    std::future<GameLoop::Result> m_GameResult;  // 当前连接领取游戏命令结果的凭证
    bool                          m_ChangingView = false;
    std::deque<DeferredPacket>    m_DeferredPackets;  // 每个连接自己的入站暂存队列
    std::size_t                   m_DeferredBytes = 0;

    PlayOutbox                            m_Outbox;             // 普通 Play 包的待发队列，心跳、方块更新、玩家实体更新、区块卸载等包都进这里。
    PlayOutbox                            m_ChunkOutbox;        // 当前区块批次的待发队列。单独使用这个队列，是为了让普通包不插进批次中间。
    std::optional<PendingChunkBatch>      m_ChunkBatch;         // 当前区块批次发送的进度
    PlayerReplication                     m_PlayerReplication;  // 其他玩家对当前客户端的同步状态
    std::chrono::steady_clock::time_point m_NextPlayerSync = std::chrono::steady_clock::time_point::min();
};
