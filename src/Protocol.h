// Protocol.h

// Declares the per-client Minecraft protocol handler

#pragma once

#include "ClientSession.h"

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

        Clock::time_point            Deadline;  // 有待确认 ID 时，Deadline 是响应截止时间；否则是下次发送时间。
        std::optional<std::uint64_t> PendingId;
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

    struct PacketView {
        std::uint32_t                 Id;
        std::span<const std::uint8_t> Payload;
    };

    /**
     * @brief 从套接字读取一个完整的 Minecraft 数据包，并拆出包 ID 和载荷。
     * @param[in,out] a_Buffer 持有包 ID 和载荷的缓冲区，可供下次读取复用。
     * @param[in] a_KeepAlive Play 阶段的心跳状态，读取期间也会检查其截止时间。
     * @return 成功时返回包 ID 和载荷视图，读取或解码失败时返回 std::nullopt。
     * @note 在复用、修改或销毁缓冲区前用完载荷视图。
     */
    std::optional<PacketView> ReadPacket(std::vector<std::uint8_t>& a_Buffer, KeepAliveState* a_KeepAlive = nullptr);
    bool                      ReadPlayBytes(std::uint8_t*                          a_Data,
                                            std::size_t                            a_Size,
                                            std::chrono::steady_clock::time_point& a_PacketDeadline,
                                            KeepAliveState&                        a_KeepAlive);
    bool           CheckPlayReadDeadlines(std::chrono::steady_clock::time_point a_Now, std::chrono::steady_clock::time_point a_PacketDeadline) const;
    PlayTaskResult RunDuePlayTask(std::chrono::steady_clock::time_point a_Now, KeepAliveState& a_KeepAlive);
    std::chrono::steady_clock::time_point NextPlayWakeTime(std::chrono::steady_clock::time_point a_PacketDeadline,
                                                           const KeepAliveState&                 a_KeepAlive) const;
    bool                                  SendPacket(const std::vector<std::uint8_t>& a_Payload);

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
    bool UpdateChunkView(ChunkCoordinates a_Center);
    bool SendChunkBatch(std::chrono::steady_clock::time_point a_StartedAt);
    // Play 包处理函数返回 false 时结束连接。
    bool HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload);
    bool HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);
    bool HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload);
    bool HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload);
    bool HandlePlayerAction(std::span<const std::uint8_t> a_Payload);
    bool DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive);
    void RunPlayLoop();

    int                                      m_Socket;
    std::string                              m_StatusResponse;
    std::shared_ptr<const ConfigurationData> m_ConfigurationData;
    std::shared_ptr<World>                   m_World;
    ClientSession                            m_Session;
};
