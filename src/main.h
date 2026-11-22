// main.h

// Declares the minimal Minecraft status server

#pragma once

#include <cstdint>
#include <string>

class Server {
   public:
    explicit Server(std::uint16_t a_Port);
    ~Server();

    int Run();

   private:
    bool LoadStatusResponse(std::string& a_Response);
    bool StartListening();

    std::uint16_t m_Port;
    int           m_Listener;
    std::string   m_StatusResponse;
};