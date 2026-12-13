#include "PacketWriter.h"

#include "PacketEncoding.h"

#include <cerrno>
#include <cstddef>
#include <vector>

#include <sys/socket.h>
#include <zlib.h>

namespace {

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

}  // namespace

std::vector<std::uint8_t> PacketWriter::Frame(std::span<const std::uint8_t> a_Payload, PacketFraming a_Framing) {
    if (a_Payload.empty() || a_Payload.size() > PacketFraming::MaxPacketSize) { return {}; }

    std::uint32_t             DataLength = 0;
    std::vector<std::uint8_t> Compressed;
    if (a_Framing.ShouldCompress(a_Payload.size())) {
        DataLength  = static_cast<std::uint32_t>(a_Payload.size());
        uLongf Size = compressBound(DataLength);
        Compressed.resize(Size);
        if (compress2(Compressed.data(), &Size, a_Payload.data(), DataLength, Z_BEST_SPEED) != Z_OK) { return {}; }
        a_Payload = std::span(Compressed).first(Size);
    }

    // 启用压缩后，小包也必须带一个值为 0 的 Data Length。
    auto Length = static_cast<std::uint32_t>(a_Payload.size());
    if (a_Framing.CompressionEnabled()) { Length += PacketEncoding::VarIntSize(DataLength); }
    std::vector<std::uint8_t> Packet;
    Packet.reserve(Length + PacketFraming::MaxLengthBytes);
    PacketEncoding::AppendVarInt(Packet, Length);
    if (a_Framing.CompressionEnabled()) { PacketEncoding::AppendVarInt(Packet, DataLength); }
    Packet.insert(Packet.end(), a_Payload.begin(), a_Payload.end());
    return Packet;
}

bool PacketWriter::Send(int a_Socket, std::span<const std::uint8_t> a_Payload, PacketFraming a_Framing) {
    const auto Packet = Frame(a_Payload, a_Framing);
    return !Packet.empty() && SendExact(a_Socket, Packet.data(), Packet.size());
}
