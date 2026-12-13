// Server.cpp

// Implements the TCP listener and server status response

#include "Server.h"

#include "Game/GameLoop.h"
#include "Game/PlayerRegistry.h"
#include "Session/ConfigurationData.h"
#include "Session/Connection.h"
#include "Session/SessionPackets.h"
#include "World/World.h"

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

constexpr char Base64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/**
 * @brief 将字节数据编码为 Base64 字符串。
 * @param a_Data 输入的字节数据。
 */
std::string EncodeBase64(const std::vector<std::uint8_t>& a_Data) {
    std::string Result;
    Result.reserve(((a_Data.size() + 2) / 3) * 4);

    for (std::size_t Index = 0; Index < a_Data.size(); Index += 3) {
        const std::size_t   Remaining = a_Data.size() - Index;
        const std::uint32_t First     = a_Data[Index];
        const std::uint32_t Second    = (Remaining > 1) ? a_Data[Index + 1] : 0;
        const std::uint32_t Third     = (Remaining > 2) ? a_Data[Index + 2] : 0;
        const std::uint32_t Triple    = (First << 16) | (Second << 8) | Third;

        Result.push_back(Base64Alphabet[(Triple >> 18) & 0x3f]);
        Result.push_back(Base64Alphabet[(Triple >> 12) & 0x3f]);
        Result.push_back((Remaining > 1) ? Base64Alphabet[(Triple >> 6) & 0x3f] : '=');
        Result.push_back((Remaining > 2) ? Base64Alphabet[Triple & 0x3f] : '=');
    }
    return Result;
}

}  // namespace

Server::Server(std::uint16_t a_Port, std::string a_ConfigurationSnapshotPath, std::string a_WorldDirectory, PacketFraming a_Framing)
    : m_Port(a_Port),
      m_Listener(-1),
      m_ConfigurationSnapshotPath(std::move(a_ConfigurationSnapshotPath)),
      m_WorldDirectory(std::move(a_WorldDirectory)),
      m_Framing(a_Framing) {}

Server::~Server() {
    if (m_Listener >= 0) { close(m_Listener); }
}

bool Server::LoadStatusIcon(std::string& a_Icon) {
    std::ifstream IconFile("favicon.png", std::ios::binary);
    if (!IconFile) {
        std::cerr << "Could not open favicon.png; run the server from the project or build directory.\n";
        return false;
    }

    const std::vector<std::uint8_t> Icon{std::istreambuf_iterator<char>(IconFile), std::istreambuf_iterator<char>()};
    if (Icon.empty()) {
        std::cerr << "favicon.png is empty.\n";
        return false;
    }

    a_Icon = EncodeBase64(Icon);
    return true;
}

bool Server::StartListening() {
    m_Listener = socket(AF_INET, SOCK_STREAM, 0);
    if (m_Listener < 0) {
        std::cerr << "socket: " << std::strerror(errno) << '\n';
        return false;
    }

    int ReuseAddress = 1;
    if (setsockopt(m_Listener, SOL_SOCKET, SO_REUSEADDR, &ReuseAddress, sizeof(ReuseAddress)) < 0) {
        std::cerr << "setsockopt: " << std::strerror(errno) << '\n';
        return false;
    }

    sockaddr_in Address{};
    Address.sin_family      = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_ANY);
    Address.sin_port        = htons(m_Port);
    if ((bind(m_Listener, reinterpret_cast<sockaddr*>(&Address), sizeof(Address)) < 0) || (listen(m_Listener, SOMAXCONN) < 0)) {
        std::cerr << "Could not listen on port " << m_Port << ": " << std::strerror(errno) << '\n';
        return false;
    }
    return true;
}

int Server::Run() {
    if (!LoadStatusIcon(m_StatusIcon)) { return 1; }

    auto        Configuration = std::make_shared<ConfigurationData>();
    std::string ConfigurationError;
    if (!Configuration->LoadFromFile(m_ConfigurationSnapshotPath, ConfigurationError)) {
        std::cerr << ConfigurationError << '\n';
        return 1;
    }

    std::shared_ptr<World> SharedWorld;
    try {
        SharedWorld = std::make_shared<World>(m_WorldDirectory);
    } catch (const std::exception& Error) {
        std::cerr << "Could not open world directory " << m_WorldDirectory << ": " << Error.what() << '\n';
        return 1;
    }

    // 忽略 SIGPIPE 信号，以防止在客户端断开连接时导致服务器崩溃。
    std::signal(SIGPIPE, SIG_IGN);
    if (!StartListening()) { return 1; }

    const auto Players = std::make_shared<PlayerRegistry>();
    const auto Game    = std::make_shared<GameLoop>(SharedWorld, Players, PlayerStateStorage(m_WorldDirectory));
    const auto Packets = std::make_shared<SessionPackets>(m_Framing);
    std::cout << Connection::VersionName << " listening on port " << m_Port << '\n';
    while (true) {
        const int ClientSocket = accept(m_Listener, nullptr, nullptr);
        if (ClientSocket < 0) {
            // 如果 accept 调用被中断（例如，由于信号处理），则继续循环以重新尝试接受连接。
            if (errno == EINTR) { continue; }
            std::cerr << "accept: " << std::strerror(errno) << '\n';
            return 1;
        }

        try {
            std::thread([ClientSocket, StatusIcon = m_StatusIcon, Configuration, SharedWorld, Players, Game, Packets]() mutable {
                Connection Client(ClientSocket, std::move(StatusIcon), Configuration, SharedWorld, Players, Game, Packets);
                Client.Handle();
            }).detach();
        } catch (const std::system_error& Error) {
            std::cerr << "Could not start client thread: " << Error.what() << '\n';
            close(ClientSocket);
        }
    }
}
