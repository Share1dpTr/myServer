#include "PacketReader.h"

#include <sys/socket.h>
#include <cerrno>

namespace {
constexpr std::uint32_t MaxPacketSize = 1024 * 1024;
}

PacketReader::Result PacketReader::Read(int a_Socket, int a_Flags) {
    if (m_ReadingBody) { return ReadBody(a_Socket, a_Flags); }
    return ReadLengthPrefix(a_Socket, a_Flags);
}

PacketReader::Result PacketReader::ReadLengthPrefix(int a_Socket, int a_Flags) {
    // 每次读取一个字节，再检查 VarInt 的最高位是否为 1。
    const auto NextByte = std::span(m_Prefix).subspan(m_BytesRead, 1);
    const auto Status   = ReceiveInto(a_Socket, a_Flags, NextByte);
    if (Status != Result::Progress) { return Status; }

    const bool HasMoreBytes = (NextByte.front() & 0x80) != 0;  // 每个字节的最高位 = 1 表示还有下一个字节
    if (HasMoreBytes) {
        if (m_BytesRead == m_Prefix.size()) { return Result::Failed; }
        return Result::Progress;
    }

    std::size_t   Offset = 0;
    std::uint32_t Length = 0;
    if (!PacketDecoding::ReadVarInt(std::span(m_Prefix).first(m_BytesRead), Offset, Length) || (Length == 0) || (Length > MaxPacketSize)) {
        return Result::Failed;
    }

    m_Body.resize(Length);
    m_BytesRead   = 0;
    m_ReadingBody = true;
    return Result::Progress;
}

PacketReader::Result PacketReader::ReadBody(int a_Socket, int a_Flags) {
    // 从上次的偏移量继续，最多读取当前包体剩余的字节。
    const auto RemainingBody = std::span(m_Body).subspan(m_BytesRead);
    if (RemainingBody.empty()) { return Result::Complete; }

    const auto Status = ReceiveInto(a_Socket, a_Flags, RemainingBody);
    if (Status != Result::Progress) { return Status; }
    return (m_BytesRead == m_Body.size()) ? Result::Complete : Result::Progress;
}

PacketReader::Result PacketReader::ReceiveInto(int a_Socket, int a_Flags, std::span<std::uint8_t> a_Target) {
    const auto BytesRead = recv(a_Socket, a_Target.data(), a_Target.size(), a_Flags);
    if (BytesRead == 0) { return Result::Failed; }
    if (BytesRead < 0) {
        if (errno == EINTR) { return Result::Interrupted; }
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) { return Result::WouldBlock; }
        return Result::Failed;
    }

    m_BytesRead += static_cast<std::size_t>(BytesRead);
    return Result::Progress;
}

std::optional<PacketReader::PacketView> PacketReader::TakePacket() {
    if (!m_ReadingBody || (m_BytesRead != m_Body.size())) { return std::nullopt; }

    // 重置读取进度，保留包体供本次分发直接使用。
    m_BytesRead   = 0;
    m_ReadingBody = false;

    std::size_t   Offset = 0;
    std::uint32_t Id     = 0;
    if (!PacketDecoding::ReadVarInt(m_Body, Offset, Id)) { return std::nullopt; }
    return PacketView{Id, std::span<const std::uint8_t>(m_Body).subspan(Offset)};
}

std::optional<PacketReader::PacketView> PacketReader::ReadBlocking(int a_Socket) {
    while (true) {
        switch (Read(a_Socket, 0)) {
            case Result::Progress:
            case Result::Interrupted: continue;
            case Result::Complete: return TakePacket();
            case Result::WouldBlock:
            case Result::Failed: return std::nullopt;
        }
    }
}
