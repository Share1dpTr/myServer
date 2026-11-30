#include "PacketReader.h"

#include <sys/socket.h>
#include <cerrno>

namespace {
constexpr std::uint32_t MaxPacketSize = 1024 * 1024;
}

PacketReader::Result PacketReader::Read(int a_Socket, int a_Flags) {
    // 长度前缀逐字节读取，包体读取量限制在当前包的剩余长度内。

    // 待取的长度前缀或者包体
    auto Target = m_ReadingBody ? std::span(m_Body).subspan(m_BytesRead) : std::span(m_Prefix).subspan(m_BytesRead, 1);

    if (Target.empty()) { return Result::Complete; }

    const auto BytesRead = recv(a_Socket, Target.data(), Target.size(), a_Flags);
    if (BytesRead == 0) { return Result::Failed; }
    if (BytesRead < 0) {
        if (errno == EINTR) { return Result::Interrupted; }
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) { return Result::WouldBlock; }
        return Result::Failed;
    }

    m_BytesRead += static_cast<std::size_t>(BytesRead);
    if (m_ReadingBody) { return (m_BytesRead == m_Body.size()) ? Result::Complete : Result::Progress; }

    if ((m_Prefix[m_BytesRead - 1] & 0x80) != 0) { return (m_BytesRead < m_Prefix.size()) ? Result::Progress : Result::Failed; }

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
