// Server.h

// Declares the cServer object responsible for listening and accepting clients

#pragma once

#include <cstdint>
#include <memory>
#include <string>

class ConfigurationData;

class Server {
   public:
    explicit Server(std::uint16_t a_Port, std::string a_ConfigurationSnapshotPath);
    ~Server();

    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;

    int Run();

   private:
    /**
     * @brief 加载服务器状态响应 JSON 字符串。
     * @param a_Response 输出参数，用于存储加载的 JSON 字符串。
     * @return 如果成功加载，则返回 true；否则返回 false。
     */
    bool LoadStatusResponse(std::string& a_Response);

    /**
     * @brief 启动服务器监听套接字。
     * @return 如果成功启动监听，则返回 true；否则返回 false。
     */
    bool StartListening();

    std::uint16_t m_Port;
    int           m_Listener;
    std::string   m_StatusResponse;
    std::string   m_ConfigurationSnapshotPath;
};
