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
             std::shared_ptr<World>                   a_World);
    ~Protocol();

    Protocol(const Protocol&)            = delete;
    Protocol& operator=(const Protocol&) = delete;

    void Handle();

   private:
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

    /** @brief 更新可见区块，从区块调度器 `m_Session.View.m_Batches` 构建待发送队列 `.m_PendingChunks`。
     *
     *
     * 向客户端发送待卸载区块。
     * 删除订阅者的待卸载区块映射 `m_BlockUpdates.m_Chunks` ，和发布者对应待卸载区块的订阅映射
     * `m_World.m_BlockUpdateSubscribers`，在订阅者待更新事件缓冲 `m_BlockUpdates.m_Pending` 中 删除所有包含在待卸载区块 区块内的待更新方块事件
     *
     * @note  `m_BlockUpdates.m_Pending` 不由本函数添加新的事件，添加新的事件发生在玩家和方块交互
     * (比如破坏方块)，本函数主要处理客户端和服务端的区块通信。  `m_BlockUpdates.m_Chunks` 和 `m_BlockUpdates.m_Pending`
     * 也不添加新的映射关系，实际添加映射关系发生在 `.m_PendingChunks` 向客户端发送区块 `SendChunkBatch()` 时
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

    int                                      m_Socket;
    std::string                              m_StatusResponse;
    std::shared_ptr<const ConfigurationData> m_ConfigurationData;
    std::shared_ptr<World>                   m_World;
    std::unique_ptr<BlockUpdateSubscription> m_BlockUpdates;  // 对`m_World`订阅更新
    ClientSession                            m_Session;       // 客户端连接信息，包含玩家和区块信息
};
