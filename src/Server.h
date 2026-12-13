// Server.h

// Declares the cServer object responsible for listening and accepting clients

#pragma once

#include "Protocol/PacketFraming.h"

#include <cstdint>
#include <memory>
#include <string>

class ConfigurationData;

class Server {
   public:
    Server(std::uint16_t a_Port, std::string a_ConfigurationSnapshotPath, std::string a_WorldDirectory, PacketFraming a_Framing);
    ~Server();

    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;

    int Run();

   private:
    /**
     * @brief 加载服务器图标并编码为 Base64。
     * @param a_Icon 输出参数，用于存储编码后的图标。
     * @return 如果成功加载，则返回 true；否则返回 false。
     */
    bool LoadStatusIcon(std::string& a_Icon);

    /**
     * @brief 启动服务器监听套接字。
     * @return 如果成功启动监听，则返回 true；否则返回 false。
     */
    bool StartListening();

    std::uint16_t m_Port;
    int           m_Listener;
    std::string   m_StatusIcon;
    std::string   m_ConfigurationSnapshotPath;
    std::string   m_WorldDirectory;
    PacketFraming m_Framing;
};
