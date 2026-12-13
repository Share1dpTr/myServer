#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

class ConfigurationData;
class SessionPackets;
class PlayerRegistry;
class GameLoop;
struct PlayerProfile;
class World;

class Connection {
   public:
    static constexpr std::uint32_t ProtocolVersion = 774;
    static constexpr char          VersionName[]   = "Minecraft 1.21.11";

    Connection(int                                      a_Socket,
               std::string                              a_StatusIcon,
               std::shared_ptr<const ConfigurationData> a_ConfigurationData,
               std::shared_ptr<World>                   a_World,
               std::shared_ptr<PlayerRegistry>          a_Players,
               std::shared_ptr<GameLoop>                a_Game,
               std::shared_ptr<SessionPackets>          a_Packets);
    ~Connection();

    Connection(const Connection&)            = delete;
    Connection& operator=(const Connection&) = delete;

    void Handle();

   private:
    enum class HandshakeIntent : std::uint32_t {
        Status = 1,  // 查询状态
        Login  = 2,  // 登录
    };

    struct HandshakeInfo {
        std::uint32_t   ClientProtocol;
        HandshakeIntent Intent;
    };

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
    bool HandleLogin(PlayerProfile& a_Profile);
    bool ParseLoginStart(std::span<const std::uint8_t> a_Payload, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID);
    bool SendLoginSuccess(const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID);

    // 收到有效的 Finish Configuration 确认后返回 true。
    bool HandleConfiguration();
    bool IsConfigurationSettings(std::span<const std::uint8_t> a_Payload);
    bool IsConfigurationBrandPayload(std::span<const std::uint8_t> a_Payload);

    int                                      m_Socket;
    std::string                              m_StatusIcon;
    std::shared_ptr<const ConfigurationData> m_ConfigurationData;
    std::shared_ptr<World>                   m_World;
    std::shared_ptr<PlayerRegistry>          m_Players;
    std::shared_ptr<GameLoop>                m_Game;
    std::shared_ptr<SessionPackets>          m_Packets;
};
