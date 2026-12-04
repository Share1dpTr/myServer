#include "PacketWriter.h"

#include "PacketEncoding.h"

#include <cerrno>
#include <cstddef>
#include <vector>

#include <sys/socket.h>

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

std::vector<std::uint8_t> PacketWriter::Frame(std::span<const std::uint8_t> a_Payload) {
    std::vector<std::uint8_t> Packet;
    Packet.reserve(a_Payload.size() + 5);
    PacketEncoding::AppendVarInt(Packet, static_cast<std::uint32_t>(a_Payload.size()));
    Packet.insert(Packet.end(), a_Payload.begin(), a_Payload.end());
    return Packet;
}

bool PacketWriter::Send(int a_Socket, std::span<const std::uint8_t> a_Payload) {
    const auto Packet = Frame(a_Payload);
    return SendExact(a_Socket, Packet.data(), Packet.size());
}
