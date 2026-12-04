#pragma once

#include "../Game/CreativeHotbar.h"
#include "../Game/PlayerRegistry.h"
#include "../World/BlockPosition.h"
#include "ChunkView.h"
#include "PlayOutbox.h"
#include "PlayerReplication.h"

#include <chrono>
#include <cstdint>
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
    PlaySession(int a_Socket, World& a_World, PlayerRegistry& a_Players, PlayerProfile a_Profile);
    ~PlaySession();

    PlaySession(const PlaySession&)            = delete;
    PlaySession& operator=(const PlaySession&) = delete;

    void Run();

   private:
    class BlockUpdateSignal;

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
    void PublishPlayerState();
    bool IsPlayerReady() const;
    bool HasSentBlockChunk(BlockPosition a_Position) const;
    bool SendCurrentBlockState(BlockPosition a_Position);

    // Play 包处理函数返回 false 时结束连接。

    bool HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload);
    bool HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);
    bool HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload);  // 向客户端发送区块完成后，处理向服务端回送的期望发送速率
    bool HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload);  // 更新玩家位置`m_Pose`
    bool HandlePlayerAction(std::span<const std::uint8_t> a_Payload);
    bool HandlePickItemFromBlock(std::span<const std::uint8_t> a_Payload);

    /**
     * @brief 处理客户端切换快捷栏选中槽位的请求。
     *
     * 解码并校验槽位编号，成功后更新 `m_Hotbar.SelectedSlot`。
     * 槽位必须位于 `[0, CreativeHotbar::SlotCount)` 范围内。
     *
     * @param a_Payload 数据包 ID 之后的载荷。
     * @return 槽位有效并成功更新时返回 true；载荷格式错误或槽位越界时
     *         返回 false，调用方应结束当前连接。
     */
    bool HandleSetCarriedItem(std::span<const std::uint8_t> a_Payload);

    /**
     * @brief 处理创造模式客户端对物品槽位的设置。
     *
     * 数据包包含窗口槽位编号和物品数据。当前仅接受可以直接识别的空物品
     * 或已支持的普通方块；其他物品占用槽位，但主手按空手展示。只有编号对应快捷栏
     * 的槽位才会更新 `m_Hotbar.Items`，其他有效槽位会被解析后忽略。
     *
     * @param a_Payload 数据包 ID 之后的载荷。
     * @return 载荷结构有效时返回 true；槽位或物品数据无法完整解析时返回
     *         false，调用方应结束当前连接。
     */
    bool HandleSetCreativeSlot(std::span<const std::uint8_t> a_Payload);

    /**
     * @brief 处理客户端对指定方块表面使用物品的请求，包括创造模式放置。
     *
     * 根据被点击方块和表面方向计算放置目标，并在没有待确认传送、使用主手、
     * 未命中世界边界且相关区块已经发送给客户端时，尝试用当前快捷栏物品
     * 放置方块。距离、目标为空、支撑方块和玩家碰撞箱等条件由
     * `BlockInteraction::TryPlaceBlockInCreative` 检查。
     *
     * 无论放置是否成功，都会先向客户端发送被点击方块和目标方块的当前
     * 服务端状态，再确认操作序号，以便客户端结束方块预测。
     *
     * @param a_Payload 数据包 ID 之后的载荷。
     * @return 所有响应数据包成功入队时返回 true；载荷无效或入队失败时
     *         返回 false，调用方应结束当前连接。
     */
    bool HandleUseItemOn(std::span<const std::uint8_t> a_Payload);
    bool DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);

    bool CheckPlayReadDeadlines(std::chrono::steady_clock::time_point a_Now, std::chrono::steady_clock::time_point a_PacketDeadline) const;

    bool QueueDuePlayPackets(std::chrono::steady_clock::time_point a_Now, KeepAliveState& a_KeepAlive);

    std::chrono::steady_clock::time_point NextPlayWakeTime(std::chrono::steady_clock::time_point a_PacketDeadline,
                                                           const KeepAliveState&                 a_KeepAlive) const;
    void                                  RunPlayLoop();

    int                                      m_Socket;
    World&                                   m_World;
    PlayerRegistry&                          m_Players;
    std::string                              m_Username;
    std::optional<std::int32_t>              m_EntityId;  // 实体ID，每次进游戏都会分配
    std::shared_ptr<BlockUpdateSignal>       m_BlockUpdateSignal;
    std::unique_ptr<BlockUpdateSubscription> m_BlockUpdates;  // 订阅者,对`m_World`订阅更新，存有待更新的方块事件
    bool                                     m_PlayerLoaded = false;
    PlayerPose                               m_Pose;
    std::optional<std::uint32_t>             m_PendingTeleportId;  // 等待客户端确认的传送 ID。
    ChunkView                                m_View;               // 已发送区块和待发批次
    CreativeHotbar                           m_Hotbar;             // 快捷栏及选中的槽位

    PlayOutbox                            m_Outbox;             // 普通 Play 包的待发队列，心跳、方块更新、玩家实体更新、区块卸载等包都进这里。
    PlayOutbox                            m_ChunkOutbox;        // 当前区块批次的待发队列。单独使用这个队列，是为了让普通包不插进批次中间。
    std::optional<PendingChunkBatch>      m_ChunkBatch;         // 当前区块批次发送的进度
    PlayerReplication                     m_PlayerReplication;  // 其他玩家对当前客户端的同步状态
    std::chrono::steady_clock::time_point m_NextPlayerSync = std::chrono::steady_clock::time_point::min();
};
