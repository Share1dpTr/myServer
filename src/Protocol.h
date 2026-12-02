// Protocol.h

// Declares the per-client Minecraft protocol handler

#pragma once

#include "ClientSession.h"
#include "World/BlockPosition.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

class ConfigurationData;
class BlockUpdateSubscription;
class World;

class Protocol {
   public:
    static constexpr std::uint32_t ProtocolVersion = 774;

    Protocol(int                                      a_Socket,
             std::string                              a_StatusResponse,
             std::shared_ptr<const ConfigurationData> a_ConfigurationData,
             std::shared_ptr<World>                   a_World,
             std::shared_ptr<PlayerRegistry>          a_Players);
    ~Protocol();

    Protocol(const Protocol&)            = delete;
    Protocol& operator=(const Protocol&) = delete;

    void Handle();

   private:
    class BlockUpdateSignal;

    // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间。
    struct KeepAliveState {
        using Clock = std::chrono::steady_clock;

        Clock::time_point            Deadline;   // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间
        std::optional<std::uint64_t> PendingId;  // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间
    };

    enum class PlayTaskResult {
        Idle,
        Sent,
        Failed,
    };

    enum class HandshakeIntent : std::uint32_t {
        Status = 1,  // 查询状态
        Login  = 2,  // 登录
    };

    struct HandshakeInfo {
        std::uint32_t   ClientProtocol;
        HandshakeIntent Intent;
    };

    bool SendPacket(const std::vector<std::uint8_t>& a_Payload);

    /**
     * @brief 解析客户端发送的握手数据包。
     * @param a_Payload 握手数据包的载荷。
     * @return 成功时返回客户端协议版本和握手意图，失败时返回 std::nullopt。
     */
    static std::optional<HandshakeInfo> ParseHandshake(std::span<const std::uint8_t> a_Payload);

    // 处理客户端的状态请求和 Ping 请求。
    void HandleStatus();
    bool SendStatusResponse();

    // 收到有效的 Login Acknowledged 后返回 true。
    bool HandleLogin();
    bool ParseLoginStart(std::span<const std::uint8_t> a_Payload, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID);
    bool SendLoginSuccess(const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID);

    // 收到有效的 Finish Configuration 确认后返回 true。
    bool HandleConfiguration();
    bool IsConfigurationSettings(std::span<const std::uint8_t> a_Payload);
    bool IsConfigurationBrandPayload(std::span<const std::uint8_t> a_Payload);

    // 初始化最小世界，并保持 Play 阶段连接。

    void HandlePlay();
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
     * 如果发生了区块卸载，还会清空已记录的玩家快照修订号，使下一轮玩家同步重新过滤当前可见的玩家。
     *
     * @param a_Center 客户端新的区块中心坐标。
     * @return 视区中心包和所有区块卸载包均发送成功时返回 true；任一发送失败时
     *         返回 false，调用方应结束当前连接。
     * @note 本函数不会向新区块登记方块更新订阅，也不会添加方块事件；这些操作
     *       在后续 `SendChunkBatch` 获取区块快照时完成。
     */
    bool UpdateChunkView(ChunkCoordinates a_Center);

    /**
     * @brief 尝试从区块调度器 `m_Session.View.m_Batches` 的待发送队列 `.m_PendingChunks` 向客户端发送区块。
     *
     * 此外，让订阅者 `m_BlockUpdates` 获取 `m_World` 区块快照，同时向发布者订阅区块 ，方便后续发布者更新通知订阅者
     *
     * @param a_StartedAt 本批开始发送时的单调时钟时间，如果早于下批次的时间则不发送区块数据。
     * @return 整批数据全部发送成功时返回 true；任一数据包发送失败时返回 false，
     */
    bool SendChunkBatch(std::chrono::steady_clock::time_point a_StartedAt);

    /**
     * @brief  从订阅者`m_BlockUpdates` 的待更新方块事件的缓冲 `.m_Pending` 中取出待发送的事件，然后向客户端发送更新后的方块
     *
     */
    bool SendPendingBlockUpdates();
    bool SyncVisiblePlayers();
    void PublishPlayerPose();
    bool IsPlayerReady() const;
    bool HasSentBlockChunk(BlockPosition a_Position) const;
    bool SendCurrentBlockState(BlockPosition a_Position);

    // Play 包处理函数返回 false 时结束连接。

    bool HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload);
    bool HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);
    bool HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload);  // 向客户端发送区块完成后，处理向服务端回送的期望发送速率
    bool HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload);  // 更新玩家位置`m_Session.Pose`
    bool HandlePlayerAction(std::span<const std::uint8_t> a_Payload);

    /**
     * @brief 处理客户端切换快捷栏选中槽位的请求。
     *
     * 解码并校验槽位编号，成功后更新 `m_Session.Hotbar.SelectedSlot`。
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
     * 或普通泥土；其他物品会映射为 `HotbarItem::Empty`。只有编号对应快捷栏
     * 的槽位才会更新 `m_Session.Hotbar.Items`，其他有效槽位会被解析后忽略。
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
     * @return 所有响应数据包发送成功时返回 true；载荷无效或发送失败时
     *         返回 false，调用方应结束当前连接。
     */
    bool HandleUseItemOn(std::span<const std::uint8_t> a_Payload);
    bool DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);

    bool CheckPlayReadDeadlines(std::chrono::steady_clock::time_point a_Now, std::chrono::steady_clock::time_point a_PacketDeadline) const;

    /**
     *
     */
    PlayTaskResult RunDuePlayTask(std::chrono::steady_clock::time_point a_Now, KeepAliveState& a_KeepAlive);

    std::chrono::steady_clock::time_point NextPlayWakeTime(std::chrono::steady_clock::time_point a_PacketDeadline,
                                                           const KeepAliveState&                 a_KeepAlive) const;
    void                                  RunPlayLoop();

    int                                              m_Socket;
    std::string                                      m_StatusResponse;
    std::shared_ptr<const ConfigurationData>         m_ConfigurationData;
    std::shared_ptr<World>                           m_World;
    std::shared_ptr<PlayerRegistry>                  m_Players;
    std::shared_ptr<BlockUpdateSignal>               m_BlockUpdateSignal;
    std::unique_ptr<BlockUpdateSubscription>         m_BlockUpdates;        // 对`m_World`订阅更新
    ClientSession                                    m_Session;             // 客户端连接信息，包含玩家和区块信息
    std::unordered_map<std::int32_t, PlayerSnapshot> m_VisiblePlayers;      // 此客户端已经收到的玩家实体和姿态。
    std::optional<std::uint64_t>                     m_SeenPlayerRevision;  // 最近一次处理过的全服玩家快照修订号；空值表示下次强制同步。
    std::chrono::steady_clock::time_point            m_NextPlayerSync = std::chrono::steady_clock::time_point::min();
};
