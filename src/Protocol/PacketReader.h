#pragma once

#include "PacketFraming.h"

#include <array>
#include <optional>
#include <span>
#include <vector>

class PacketReader {
   public:
    explicit PacketReader(PacketFraming a_Framing = {}) : m_Framing(a_Framing) {}

    struct PacketView {
        std::uint32_t                 Id;
        std::span<const std::uint8_t> Payload;
    };

    enum class Result {
        Progress,     // 已读到字节，仍需继续收包。
        Complete,     // 已收到完整包体，可以调用 TakePacket。
        WouldBlock,   // 当前无数据，或阻塞读取已超时。
        Interrupted,  // recv 被信号中断，本次没有读取字节。
        Failed,       // 连接关闭、读取失败或长度前缀无效。
    };

    // 最多调用一次 recv，保留长度前缀和包体的读取进度。
    Result Read(int a_Socket, int a_Flags);

    // 取出完整包的 ID 和载荷。再次读取或销毁读取器前须用完视图。
    std::optional<PacketView> TakePacket();

    // 用于需要按顺序接收完整包的阻塞阶段。
    std::optional<PacketView> ReadBlocking(int a_Socket);

   private:
    PacketFraming                                           m_Framing;
    std::array<std::uint8_t, PacketFraming::MaxLengthBytes> m_Prefix{};
    std::vector<std::uint8_t>                               m_Body;          // 线上帧体
    std::vector<std::uint8_t>                               m_Uncompressed;  // 解压后复用，保证 PacketView 在下次读取前有效
    std::size_t                                             m_BytesRead   = 0;
    bool                                                    m_ReadingBody = false;
};
