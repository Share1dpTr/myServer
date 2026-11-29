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

    enum class State {
        Handshaking,
        Status,
        Login,
        Configuration,
        Play,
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
    bool           ReadPlayBytes(std::uint8_t*                          a_Data,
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
     * @param a_ClientProtocol 输出参数，用于存储客户端协议版本号。
     * @return 如果解析成功，则返回 true；否则返回 false。
     */
    bool ParseHandshake(std::span<const std::uint8_t> a_Payload, std::uint32_t& a_ClientProtocol);

    // 处理客户端的状态请求和 Ping 请求。
    void HandleStatus();
    bool SendStatusResponse();

    // 处理客户端的登录请求和配置请求。
    void HandleLogin();
    bool ParseLoginStart(std::span<const std::uint8_t> a_Payload, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID);
    bool SendLoginSuccess(const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID);

    // 处理客户端的配置请求和已知资源包选择。
    void HandleConfiguration();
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
    State                                    m_State;
    std::string                              m_StatusResponse;
    std::shared_ptr<const ConfigurationData> m_ConfigurationData;
    std::shared_ptr<World>                   m_World;
    ClientSession                            m_Session;
};
