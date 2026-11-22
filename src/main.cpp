// main.cpp

// Implements the minimal Minecraft status server

#include "main.h"

#include <arpa/inet.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

constexpr std::int32_t  ProtocolVersion        = 774;
constexpr std::uint32_t MaxPacketSize          = 1024 * 1024;
constexpr std::size_t   MaxServerAddressLength = 255;
constexpr std::size_t   MaxUsernameLength      = 16;
constexpr char          Base64Alphabet[]       = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/**
 * @brief 从套接字中读取指定大小的字节数据。
 * @param a_Socket 套接字描述符。
 * @param a_Data 输出缓冲区，用于存储读取的字节数据。
 * @param a_Size 要读取的字节数。
 * @return 如果成功读取指定大小的字节数据，则返回 true；否则返回 false。
 */
bool ReadExact(int a_Socket, std::uint8_t* a_Data, std::size_t a_Size) {
    while (a_Size > 0) {
        const auto BytesRead = recv(a_Socket, a_Data, a_Size, 0);
        if (BytesRead == 0) { return false; }
        if (BytesRead < 0) {
            if (errno == EINTR) { continue; }  // 如果调用被中断，则继续读取。
            return false;
        }

        a_Data += BytesRead;  // 移动指针以指向下一个要读取的位置。
        a_Size -= static_cast<std::size_t>(BytesRead);
    }
    return true;
}

/**
 * @brief 将指定大小的字节数据发送到套接字。
 * @param a_Socket 套接字描述符。
 * @param a_Data 要发送的字节数据。
 * @param a_Size 要发送的字节数。
 * @return 如果成功发送指定大小的字节数据，则返回 true；否则返回 false。
 */
bool SendExact(int a_Socket, const std::uint8_t* a_Data, std::size_t a_Size) {
    while (a_Size > 0) {
        const auto BytesSent = send(a_Socket, a_Data, a_Size, 0);
        if (BytesSent < 0) {
            if (errno == EINTR) { continue; }
            return false;
        }
        if (BytesSent == 0) { return false; }

        a_Data += BytesSent;
        a_Size -= static_cast<std::size_t>(BytesSent);
    }
    return true;
}

/**
 * @brief 将一个 VarInt 值编码为字节流，并追加到输出缓冲区中。
 * @param a_Output 输出缓冲区，用于存储编码后的字节流。
 * @param a_Value 要编码的 VarInt 值。
 */
void AppendVarInt(std::vector<std::uint8_t>& a_Output, std::uint32_t a_Value) {
    do {
        auto Byte = static_cast<std::uint8_t>(a_Value & 0x7f);
        a_Value >>= 7;
        if (a_Value != 0) { Byte |= 0x80; }
        a_Output.push_back(Byte);
    } while (a_Value != 0);
}

/**
 * @brief 从字节流中读取一个 VarInt 值。
 * @param a_Input 输入字节流。
 * @param a_Offset 输入偏移量，读取后会更新。
 * @param a_Value 输出的 VarInt 值。
 * @return 如果成功读取，则返回 true；否则返回 false。
 */
bool ReadVarInt(const std::vector<std::uint8_t>& a_Input, std::size_t& a_Offset, std::uint32_t& a_Value) {
    a_Value = 0;
    for (unsigned Index = 0; Index < 5; ++Index) {
        if (a_Offset >= a_Input.size()) { return false; }

        const auto Byte = a_Input[a_Offset++];
        if ((Index == 4) && ((Byte & 0xf0) != 0)) { return false; }

        a_Value |= static_cast<std::uint32_t>(Byte & 0x7f) << (Index * 7);
        if ((Byte & 0x80) == 0) { return true; }
    }
    return false;
}

/**
 * @brief 从套接字中读取一个 Minecraft 数据包。
 * @param a_Socket 套接字描述符。
 * @param a_Packet 输出数据包。
 * @return 如果成功读取，则返回 true；否则返回 false。
 */
bool ReadPacket(int a_Socket, std::vector<std::uint8_t>& a_Packet) {
    std::uint32_t Length = 0;

    // Minecraft 的 TCP 包格式是[VarInt 长度前缀][payload（长度为 Length 字节）]
    // VarInt 编码规则（Minecraft / protobuf 通用）
    // 解析 VarInt 长度前缀(1-5 字节)

    // 每个字节的低 7 位是有效数据；
    // 最高位（0x80）是「继续标志」：为 1 表示后面还有字节，为 0 表示这是最后一个字节；

    for (unsigned Index = 0; Index < 5; ++Index) {
        std::uint8_t Byte = 0;
        if (!ReadExact(a_Socket, &Byte, 1)) { return false; }
        if ((Index == 4) && ((Byte & 0xf0) != 0)) {
            // 32 位整数最多用第 5 字节的低4位表示（5×7 = 35 位，够 32 位）。
            return false;
        }

        Length |= static_cast<std::uint32_t>(Byte & 0x7f) << (Index * 7);

        if ((Byte & 0x80) == 0) {  // 处理最后字节
            if ((Length == 0) || (Length > MaxPacketSize)) { return false; }
            a_Packet.resize(Length);
            return ReadExact(a_Socket, a_Packet.data(), a_Packet.size());
        }
    }
    return false;
}

bool SendPacket(int a_Socket, const std::vector<std::uint8_t>& a_Payload) {
    std::vector<std::uint8_t> Packet;
    Packet.reserve(a_Payload.size() + 5);

    AppendVarInt(Packet, static_cast<std::uint32_t>(a_Payload.size()));
    Packet.insert(Packet.end(), a_Payload.begin(), a_Payload.end());
    return SendExact(a_Socket, Packet.data(), Packet.size());
}

/**
 * @brief 解析传入的 Minecraft 握手数据包。
 */
bool ParseHandshake(const std::vector<std::uint8_t>& a_Packet, std::uint32_t& a_ClientProtocol, std::uint32_t& a_NextState) {
    // Minecraft 握手数据包格式：
    // [Packet ID: VarInt = 0]
    // [Protocol Version: VarInt] 映射到 Minecraft 版本号， 1.20.5 和 1.20.6 -> 766
    // ![Server Address: String = VarInt 长度 + UTF-8 字节] 用户填写的服务器地址，长度最大为 255 字节
    // ![Server Port: Unsigned Short = 2 字节，大端] 默认端口 25565
    // [Next State: VarInt]   // 1 = status（查状态），2 = login（登录）

    std::size_t   Offset         = 0;
    std::uint32_t PacketId       = 0;
    std::uint32_t AddressLength  = 0;

    // 跳过地址字符串和端口
    if (!ReadVarInt(a_Packet, Offset, PacketId) || (PacketId != 0) || !ReadVarInt(a_Packet, Offset, a_ClientProtocol) ||
        !ReadVarInt(a_Packet, Offset, AddressLength) || (AddressLength > MaxServerAddressLength) ||
        (Offset + AddressLength + 2 > a_Packet.size()) /*剩余空间必须够放「地址字符串 : 端口」*/) {
        return false;
    }

    Offset += AddressLength + 2;
    // TODO: 目前只支持 Status 和 Login 握手，后续再加入 Configuration 和 Play 状态。
    return ReadVarInt(a_Packet, Offset, a_NextState) &&
           ((a_NextState == 1) || (a_NextState == 2)) &&
           (Offset == a_Packet.size());
}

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

bool SendStatusResponse(int a_Socket, const std::string& a_Response) {
    std::vector<std::uint8_t> Payload;
    Payload.reserve(a_Response.size() + 6);
    AppendVarInt(Payload, 0);                                              //[Packet ID: VarInt = 0]
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_Response.size()));  //[JSON 字节数: VarInt]
    Payload.insert(Payload.end(), a_Response.begin(), a_Response.end());   //[JSON 字节载荷]
    return SendPacket(a_Socket, Payload);
}

/**
 * @brief 解析客户端发送的 Login Start 数据包。
 * @param a_Packet 客户端数据包。
 * @param a_Username 输出的玩家名称。
 * @param a_PlayerUUID 输出的客户端 UUID。
 * @return 如果数据包格式有效，则返回 true；否则返回 false。
 */
bool ParseLoginStart(const std::vector<std::uint8_t>& a_Packet, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID) {
    std::size_t   Offset   = 0;
    std::uint32_t PacketId = 0;
    std::uint32_t NameLength = 0;
    if (!ReadVarInt(a_Packet, Offset, PacketId) || (PacketId != 0) ||
        !ReadVarInt(a_Packet, Offset, NameLength) ||
        (NameLength == 0) || (NameLength > MaxUsernameLength) ||
        (Offset + NameLength + a_PlayerUUID.size() != a_Packet.size())) {
        return false;
    }

    a_Username.assign(
        reinterpret_cast<const char*>(a_Packet.data() + Offset),
        NameLength
    );
    for (const auto Character : a_Username) {
        if (!(
            ((Character >= 'a') && (Character <= 'z')) ||
            ((Character >= 'A') && (Character <= 'Z')) ||
            ((Character >= '0') && (Character <= '9')) ||
            (Character == '_')
        )) {
            return false;
        }
    }

    Offset += NameLength;
    std::copy_n(a_Packet.begin() + static_cast<std::ptrdiff_t>(Offset), a_PlayerUUID.size(), a_PlayerUUID.begin());
    return true;
}

/**
 * @brief 发送 Login Success 数据包。
 * @param a_Socket 客户端套接字。
 * @param a_Username 玩家名称。
 * @param a_PlayerUUID 玩家 UUID。
 * @return 如果数据包成功发送，则返回 true；否则返回 false。
 */
bool SendLoginSuccess(int a_Socket, const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID) {
    std::vector<std::uint8_t> Payload;
    Payload.reserve(a_Username.size() + a_PlayerUUID.size() + 8);
    AppendVarInt(Payload, 0x02);  // Login Success packet ID.
    Payload.insert(Payload.end(), a_PlayerUUID.begin(), a_PlayerUUID.end());
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_Username.size()));
    Payload.insert(Payload.end(), a_Username.begin(), a_Username.end());
    AppendVarInt(Payload, 0);  // No profile properties in offline mode.
    return SendPacket(a_Socket, Payload);
}

/**
 * @brief 检查客户端是否确认了 Login Success。
 */
bool IsLoginAcknowledged(const std::vector<std::uint8_t>& a_Packet) {
    std::size_t Offset = 0;
    std::uint32_t PacketId = 0;
    return ReadVarInt(a_Packet, Offset, PacketId) && (PacketId == 0x03) && (Offset == a_Packet.size());
}

void HandleStatus(int a_Socket, const std::string& a_Response) {
    std::vector<std::uint8_t> Packet;
    while (ReadPacket(a_Socket, Packet)) {
        std::size_t   Offset   = 0;
        std::uint32_t PacketId = 0;
        if (!ReadVarInt(Packet, Offset, PacketId)) { return; }

        if ((PacketId == 0) && (Offset == Packet.size())) {
            if (!SendStatusResponse(a_Socket, a_Response)) { return; }
        } else if ((PacketId == 1) && (Packet.size() == Offset + 8)) {
            // 处理 Ping 请求数据包
            std::vector<std::uint8_t> Pong{1};
            Pong.insert(Pong.end(), Packet.begin() + static_cast<std::ptrdiff_t>(Offset), Packet.end());
            SendPacket(a_Socket, Pong);
            return;
        } else {
            return;
        }
    }
}

void HandleLogin(int a_Socket) {
    std::vector<std::uint8_t> Packet;
    std::array<std::uint8_t, 16> PlayerUUID{};
    std::string Username;

    if (!ReadPacket(a_Socket, Packet) || !ParseLoginStart(Packet, Username, PlayerUUID) ||
        !SendLoginSuccess(a_Socket, Username, PlayerUUID)) {
        return;
    }

    // Login Success 后客户端会发送 Login Acknowledged；Configuration 阶段尚未实现。
    if (!ReadPacket(a_Socket, Packet) || !IsLoginAcknowledged(Packet)) {
        return;
    }
}

void HandleClient(int a_Socket, const std::string& a_Response) {
    timeval Timeout{5, 0};
    if ((setsockopt(a_Socket, SOL_SOCKET, SO_RCVTIMEO, &Timeout, sizeof(Timeout)) < 0) ||
        (setsockopt(a_Socket, SOL_SOCKET, SO_SNDTIMEO, &Timeout, sizeof(Timeout)) < 0)) {
        std::cerr << "Could not set client socket timeout: " << std::strerror(errno) << '\n';
        return;
    }

    std::vector<std::uint8_t> Packet;
    std::uint32_t ClientProtocol = 0;
    std::uint32_t NextState = 0;
    // 读取客户端发送的第一个数据包（握手数据包）
    if (!ReadPacket(a_Socket, Packet) || !ParseHandshake(Packet, ClientProtocol, NextState)) {
        return;
    }

    if (NextState == 1) {
        HandleStatus(a_Socket, a_Response);
    } else if ((NextState == 2) && (ClientProtocol == ProtocolVersion)) {
        HandleLogin(a_Socket);
    }
}

}  // namespace

/**
 * @brief 加载状态响应 JSON 字符串。
 * @param a_Response 输出参数，用于存储加载的状态响应 JSON 字符串。
 * @return 如果成功加载状态响应，则返回 true；否则返回 false。
 */
bool Server::LoadStatusResponse(std::string& a_Response) {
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

    a_Response = "{\"version\":{\"name\":\"Minecraft 1.21.11\",\"protocol\":" + std::to_string(ProtocolVersion) +
                 "},\"players\":{\"max\":20,\"online\":0},\"description\":{\"text\":\"A minimal Minecraft status server\"},"
                 "\"favicon\":\"data:image/png;base64," +
                 EncodeBase64(Icon) + "\"}";
    return true;
}

Server::Server(std::uint16_t a_Port) : m_Port(a_Port), m_Listener(-1) {}

Server::~Server() {
    if (m_Listener >= 0) { close(m_Listener); }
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
    if (!LoadStatusResponse(m_StatusResponse) || !StartListening()) { return 1; }

    std::signal(SIGPIPE, SIG_IGN);
    std::cout << "Minecraft 1.21.11 status server listening on port " << m_Port << '\n';
    while (true) {
        const int Client = accept(m_Listener, nullptr, nullptr);
        if (Client < 0) {
            // 如果 accept 调用被中断（例如，由于信号处理），则继续循环以重新尝试接受连接。
            if (errno == EINTR) { continue; }
            std::cerr << "accept: " << std::strerror(errno) << '\n';
            return 1;
        }

        try {
            std::thread([Client, Response = m_StatusResponse] {
                HandleClient(Client, Response);
                close(Client);
            }).detach();
        } catch (const std::system_error& Error) {
            std::cerr << "Could not start client thread: " << Error.what() << '\n';
            close(Client);
        }
    }
}

/**
 * @brief 传递的字符串是否是一个有效的端口号，并将其转换为 uint16_t 类型。
 * @param a_Text 传递的字符串。
 * @param a_Port 输出参数，用于存储转换后的端口号。
 * @return 如果字符串是有效的端口号，则返回 true，并将转换后的端口号存储在 a_Port 中；否则返回 false。
 */
bool ParsePort(const char* a_Text, std::uint16_t& a_Port) {
    unsigned               Port = 0;
    const std::string_view Text(a_Text);
    const auto             Result = std::from_chars(Text.data(), Text.data() + Text.size(), Port);
    if ((Result.ec != std::errc{}) || (Result.ptr != Text.data() + Text.size()) || (Port == 0) || (Port > 65535)) { return false; }
    a_Port = static_cast<std::uint16_t>(Port);
    return true;
}

int main(int a_Argc, char** a_Argv) {
    if (a_Argc > 2) {
        std::cerr << "Usage: " << a_Argv[0] << " [port]\n";
        return 1;
    }

    std::uint16_t Port = 25565;
    if ((a_Argc == 2) && !ParsePort(a_Argv[1], Port)) {
        std::cerr << "Port must be an integer from 1 to 65535.\n";
        return 1;
    }

    Server server(Port);
    return server.Run();
}
