// Protocol.h

// Declares the per-client Minecraft protocol handler

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class ConfigurationData;

class Protocol {
   public:
    static constexpr std::uint32_t ProtocolVersion = 774;

    Protocol(int a_Socket, std::string a_StatusResponse, std::shared_ptr<const ConfigurationData> a_ConfigurationData);
    ~Protocol();

    Protocol(const Protocol&)            = delete;
    Protocol& operator=(const Protocol&) = delete;

    void Handle();

   private:
    enum class State {
        Handshaking,
        Status,
        Login,
        Configuration,
        Play,
    };

    /**
     * @brief 从套接字中读取一个完整的 Minecraft 数据包。
     * @param a_Packet 输出参数，用于存储读取到的数据包字节流
     * @return 如果成功读取到一个完整的数据包，则返回 true；否则返回 false
     */
    bool ReadPacket(std::vector<std::uint8_t>& a_Packet);
    bool SendPacket(const std::vector<std::uint8_t>& a_Payload);

    /**
     * @brief 解析客户端发送的握手数据包。
     * @param a_Packet 握手数据包的字节数据。
     * @param a_ClientProtocol 输出参数，用于存储客户端协议版本号。
     * @return 如果解析成功，则返回 true；否则返回 false。
     */
    bool ParseHandshake(const std::vector<std::uint8_t>& a_Packet, std::uint32_t& a_ClientProtocol);

    // 处理客户端的状态请求和 Ping 请求。
    void HandleStatus();
    bool SendStatusResponse();

    // 处理客户端的登录请求和配置请求。
    void HandleLogin();
    bool ParseLoginStart(const std::vector<std::uint8_t>& a_Packet, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID);
    bool SendLoginSuccess(const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID);
    bool IsLoginAcknowledged(const std::vector<std::uint8_t>& a_Packet);

    // 处理客户端的配置请求和已知资源包选择。
    void HandleConfiguration();
    bool IsConfigurationSettings(const std::vector<std::uint8_t>& a_Packet);
    bool IsConfigurationBrandPayload(const std::vector<std::uint8_t>& a_Packet);
    bool IsFinishConfigurationAcknowledged(const std::vector<std::uint8_t>& a_Packet);

    int                                     m_Socket;
    State                                   m_State;
    std::string                             m_StatusResponse;
    std::shared_ptr<const ConfigurationData> m_ConfigurationData;
};
