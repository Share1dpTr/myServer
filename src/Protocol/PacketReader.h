#pragma once

#include "PacketDecoding.h"

#include <array>
#include <optional>
#include <vector>

/**
 * [ 包长度 VarInt (5B) ][ 包 ID VarInt ][ 载荷 Payload ]
 *
 */
class PacketReader {
   public:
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

    // 取出完整包的 ID 和载荷视图。再次读取或销毁读取器前须用完视图。
    std::optional<PacketView> TakePacket();

    // 用于需要按顺序接收完整包的阻塞阶段。
    std::optional<PacketView> ReadBlocking(int a_Socket);

   private:
    Result ReadLengthPrefix(int a_Socket, int a_Flags);
    Result ReadBody(int a_Socket, int a_Flags);
    Result ReceiveInto(int a_Socket, int a_Flags, std::span<std::uint8_t> a_Target);

    std::array<std::uint8_t, PacketDecoding::MaxVarIntBytes> m_Prefix{};             // 保存逐字节接收的 VarInt 长度前缀。
    std::vector<std::uint8_t>                                m_Body;                 // 按解码出的长度存放包 ID 和载荷，缓冲区可供后续收包复用。
    std::size_t                                              m_BytesRead   = 0;      // 当前前缀或包体已读取的字节数，切换到包体时归零。
    bool                                                     m_ReadingBody = false;  // false 时读取长度前缀，true 时读取包体或等待取出完整包。
};
