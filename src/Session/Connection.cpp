#include "Connection.h"

#include "../Game/PlayerRegistry.h"
#include "../Protocol/PacketDecoding.h"
#include "../Protocol/PacketEncoding.h"
#include "../Protocol/PacketReader.h"
#include "../Protocol/PacketWriter.h"
#include "ConfigurationData.h"
#include "PlaySession.h"
#include "SessionPackets.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

using PacketDecoding::ReadString;
using PacketDecoding::ReadVarInt;
using PacketEncoding::AppendVarInt;

constexpr std::size_t MaxServerAddressLength = 255;
constexpr std::size_t MaxUsernameLength      = 16;
constexpr std::size_t MaxLocaleLength        = 16;
constexpr std::size_t MaxBrandNameLength     = 64;

constexpr std::uint32_t ServerboundLoginStart        = 0x00;
constexpr std::uint32_t ServerboundLoginAcknowledged = 0x03;

constexpr std::uint32_t ServerboundHandshake     = 0x00;
constexpr std::uint32_t ServerboundStatusRequest = 0x00;
constexpr std::uint32_t ServerboundPingRequest   = 0x01;

constexpr std::uint32_t ClientboundStatusResponse = 0x00;
constexpr std::uint32_t ClientboundPong           = 0x01;
constexpr std::uint32_t ClientboundLoginSuccess   = 0x02;
constexpr std::uint32_t ClientboundSetCompression = 0x03;

constexpr std::uint32_t ServerboundConfigurationSettings      = 0x00;  // 客户端向服务器发送配置设置数据包
constexpr std::uint32_t ServerboundConfigurationCustomPayload = 0x02;
constexpr std::uint32_t ServerboundSelectKnownPacks           = 0x07;  // 客户端向服务器发送已知资源包选择数据包
constexpr std::uint32_t ServerboundFinishConfiguration        = 0x03;  // 客户端向服务器发送配置完成数据包

bool ReadBoolean(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset) {
    if (a_Offset >= a_Input.size()) { return false; }
    return a_Input[a_Offset++] <= 1;
}

bool IsValidUsername(std::string_view a_Username) {
    return !a_Username.empty() && (a_Username.size() <= MaxUsernameLength) && std::all_of(a_Username.begin(), a_Username.end(), [](char Character) {
        return ((Character >= 'a') && (Character <= 'z')) || ((Character >= 'A') && (Character <= 'Z')) ||
               ((Character >= '0') && (Character <= '9')) || (Character == '_');
    });
}

}  // namespace

Connection::Connection(int                                      a_Socket,
                       std::string                              a_StatusIcon,
                       std::shared_ptr<const ConfigurationData> a_ConfigurationData,
                       std::shared_ptr<World>                   a_World,
                       std::shared_ptr<PlayerRegistry>          a_Players,
                       std::shared_ptr<GameLoop>                a_Game,
                       std::shared_ptr<SessionPackets>          a_Packets)
    : m_Socket(a_Socket),
      m_StatusIcon(std::move(a_StatusIcon)),
      m_ConfigurationData(std::move(a_ConfigurationData)),
      m_World(std::move(a_World)),
      m_Players(std::move(a_Players)),
      m_Game(std::move(a_Game)),
      m_Packets(std::move(a_Packets)) {}

Connection::~Connection() {
    if (m_Socket >= 0) { close(m_Socket); }
}

std::optional<Connection::HandshakeInfo> Connection::ParseHandshake(std::span<const std::uint8_t> a_Payload) {
    // Minecraft 握手数据包格式：
    // [Protocol Version: VarInt] Minecraft 1.21.11 使用协议号 774。
    // ![Server Address: String = VarInt 长度 + UTF-8 字节] 用户填写的服务器地址，长度最大为 255 字节
    // ![Server Port: Unsigned Short = 2 字节，大端] 默认端口 25565
    // [Next State: VarInt]   // 1 = status（查状态），2 = login（登录）

    std::size_t      Offset         = 0;
    std::uint32_t    ClientProtocol = 0;
    std::uint32_t    NextState      = 0;
    std::uint16_t    Port           = 0;
    std::string_view Address;

    // 跳过地址字符串和端口
    if (!ReadVarInt(a_Payload, Offset, ClientProtocol) || !ReadString(a_Payload, Offset, MaxServerAddressLength, Address) ||
        !PacketDecoding::ReadBigEndian(a_Payload, Offset, Port) || !ReadVarInt(a_Payload, Offset, NextState) || (Offset != a_Payload.size())) {
        return std::nullopt;
    }

    const auto Intent = static_cast<HandshakeIntent>(NextState);
    if ((Intent != HandshakeIntent::Status) && (Intent != HandshakeIntent::Login)) { return std::nullopt; }
    return HandshakeInfo{ClientProtocol, Intent};
}

bool Connection::SendStatusResponse() {
    const auto        Online   = m_Players->OnlineCount();
    const std::string Response = "{\"version\":{\"name\":\"" + std::string(VersionName) + "\",\"protocol\":" + std::to_string(ProtocolVersion) +
                                 "},\"players\":{\"max\":20,\"online\":" + std::to_string(Online) +
                                 "},\"description\":{\"text\":\"A minimal Minecraft status server\"},"
                                 "\"favicon\":\"data:image/png;base64," +
                                 m_StatusIcon + "\"}";

    std::vector<std::uint8_t> Payload;
    Payload.reserve(Response.size() + 6);
    AppendVarInt(Payload, ClientboundStatusResponse);
    PacketEncoding::AppendString(Payload, Response);
    return PacketWriter::Send(m_Socket, Payload);
}

/**
 * @brief 处理客户端的状态请求和 Ping 请求。
 *
 * 服务器目录刷新时，客户端会发送状态请求数据包，服务器返回状态响应 JSON 字符串；
 * 当客户端在状态界面点击「Ping」按钮时，客户端会发送 Ping
 */
void Connection::HandleStatus() {
    PacketReader Reader;
    while (const auto Packet = Reader.ReadBlocking(m_Socket)) {
        if ((Packet->Id == ServerboundStatusRequest) && Packet->Payload.empty()) {
            if (!SendStatusResponse()) { return; }
        } else if ((Packet->Id == ServerboundPingRequest) && (Packet->Payload.size() == sizeof(std::uint64_t))) {
            // 处理 Ping 请求数据包，并将客户端的 8 字节时间戳原样回传。
            std::vector<std::uint8_t> Pong;
            AppendVarInt(Pong, ClientboundPong);
            Pong.insert(Pong.end(), Packet->Payload.begin(), Packet->Payload.end());
            PacketWriter::Send(m_Socket, Pong);
            return;
        } else {
            return;
        }
    }
}

bool Connection::ParseLoginStart(std::span<const std::uint8_t> a_Payload, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID) {
    std::size_t      Offset = 0;
    std::string_view Username;

    //   [用户名长度]
    //   [用户名]
    //   [16 字节 UUID]

    if (!ReadString(a_Payload, Offset, MaxUsernameLength, Username) || !IsValidUsername(Username) ||
        (a_Payload.size() - Offset != a_PlayerUUID.size())) {
        //! 这里暂时不检查UID，直接赋值
        return false;
    }

    a_Username.assign(Username);
    const auto UUID = a_Payload.subspan(Offset);
    std::copy(UUID.begin(), UUID.end(), a_PlayerUUID.begin());
    return true;
}

bool Connection::SendLoginSuccess(const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID) {
    std::vector<std::uint8_t> Payload;
    std::uint32_t             LoginSuccessProfilePropertyCount = 0;
    Payload.reserve(a_Username.size() + a_PlayerUUID.size() + 8);
    AppendVarInt(Payload, ClientboundLoginSuccess);
    Payload.insert(Payload.end(), a_PlayerUUID.begin(), a_PlayerUUID.end());
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_Username.size()));
    Payload.insert(Payload.end(), a_Username.begin(), a_Username.end());
    AppendVarInt(Payload, LoginSuccessProfilePropertyCount);  // No profile properties in offline mode.
    return PacketWriter::Send(m_Socket, Payload, m_Packets->Framing);
}

bool Connection::HandleLogin(PlayerProfile& a_Profile) {
    PacketReader StartReader;
    const auto   Start = StartReader.ReadBlocking(m_Socket);
    if (!Start || Start->Id != ServerboundLoginStart || !ParseLoginStart(Start->Payload, a_Profile.Username, a_Profile.Uuid)) { return false; }

    // Set Compression 自身仍为旧格式。从 Login Success 开始，两个方向都使用协商后的格式。
    if (m_Packets->Framing.CompressionEnabled()) {
        std::vector<std::uint8_t> Payload;
        AppendVarInt(Payload, ClientboundSetCompression);
        AppendVarInt(Payload, static_cast<std::uint32_t>(m_Packets->Framing.CompressionThreshold));
        if (!PacketWriter::Send(m_Socket, Payload)) { return false; }
    }
    if (!SendLoginSuccess(a_Profile.Username, a_Profile.Uuid)) { return false; }

    // Login Success 后客户端会发送 Login Acknowledged。
    PacketReader Reader(m_Packets->Framing);
    if (const auto Ack = Reader.ReadBlocking(m_Socket); !Ack || (Ack->Id != ServerboundLoginAcknowledged) || !Ack->Payload.empty()) { return false; }

    return true;
}

bool Connection::IsConfigurationSettings(std::span<const std::uint8_t> a_Payload) {
    // Minecraft 配置设置数据包格式：
    // [Locale: String]          语言标识，VarInt 字节长度 + UTF-8 字节
    // [View Distance: Byte]     客户端视距设置
    // [Chat Mode: VarInt]       聊天模式，0 = enabled, 1 = commands only, 2 = hidden
    // [Chat Colors: Boolean]    是否启用聊天颜色
    // [Displayed Skin Parts: Byte] 按位表示各个皮肤部件的显示状态
    // [Main Hand: VarInt]       主手，0 = 左手, 1 = 右手
    // [Text Filtering: Boolean]
    // [Allow Server Listings: Boolean]
    // [Particle Status: VarInt]

    std::size_t      Offset         = 0;
    std::uint32_t    ChatMode       = 0;
    std::uint32_t    MainHand       = 0;
    std::uint32_t    ParticleStatus = 0;
    std::string_view Locale;

    if (!ReadString(a_Payload, Offset, MaxLocaleLength, Locale) || (Offset >= a_Payload.size())) { return false; }

    ++Offset;  // TODO:跳过视距设置
    if (!ReadVarInt(a_Payload, Offset, ChatMode) || !ReadBoolean(a_Payload, Offset) || (Offset >= a_Payload.size())) { return false; }

    ++Offset;  // TODO:跳过显示的皮肤部件设置
    if (!ReadVarInt(a_Payload, Offset, MainHand) || !ReadBoolean(a_Payload, Offset) || !ReadBoolean(a_Payload, Offset) ||
        !ReadVarInt(a_Payload, Offset, ParticleStatus)) {
        return false;
    }

    return (ChatMode <= 2) && (MainHand <= 1) && (ParticleStatus <= 2) && (Offset == a_Payload.size());
}

bool Connection::IsConfigurationBrandPayload(std::span<const std::uint8_t> a_Payload) {
    static constexpr std::string_view BrandChannel = "minecraft:brand";

    std::size_t      Offset = 0;
    std::string_view Channel;
    std::string_view Brand;
    return ReadString(a_Payload, Offset, BrandChannel.size(), Channel) && (Channel == BrandChannel) &&
           ReadString(a_Payload, Offset, MaxBrandNameLength, Brand) && (Offset == a_Payload.size());
}

bool Connection::HandleConfiguration() {
    const auto Send = [this](const auto& a_Packet) { return PacketWriter::Send(m_Socket, a_Packet, m_Packets->Framing); };
    if (m_ConfigurationData == nullptr || !Send(m_ConfigurationData->GetFeatureFlagsPacket()) ||
        !Send(m_ConfigurationData->GetSelectKnownPacksPacket())) {
        return false;
    }

    PacketReader Reader(m_Packets->Framing);
    bool         ReceivedKnownPacksResponse = false;  // 是否收到客户端的已知资源包选择响应。

    while (const auto Packet = Reader.ReadBlocking(m_Socket)) {
        if (Packet->Id == ServerboundConfigurationSettings) {
            if (!IsConfigurationSettings(Packet->Payload)) { return false; }
        } else if (Packet->Id == ServerboundConfigurationCustomPayload) {
            if (!IsConfigurationBrandPayload(Packet->Payload)) {
                std::cerr << "Client sent an invalid Configuration brand payload.\n";
                return false;
            }
        } else if (Packet->Id == ServerboundSelectKnownPacks) {
            if (!m_ConfigurationData->IsKnownPacksResponsePayload(Packet->Payload)) {
                std::cerr << "Client sent an invalid Select Known Packs response.\n";
                return false;
            }
            ReceivedKnownPacksResponse = true;
            break;
        } else {
            return false;
        }
    }

    if (!ReceivedKnownPacksResponse) { return false; }
    for (const auto& RegistryPacket : m_ConfigurationData->GetRegistryDataPackets()) {
        if (!Send(RegistryPacket)) { return false; }
    }
    if (!Send(m_ConfigurationData->GetTagsPacket()) || !Send(m_ConfigurationData->GetFinishConfigurationPacket())) { return false; }

    const auto Ack = Reader.ReadBlocking(m_Socket);
    return Ack && (Ack->Id == ServerboundFinishConfiguration) && Ack->Payload.empty();
}

void Connection::Handle() {
    const int NoDelay = 1;
    if (setsockopt(m_Socket, IPPROTO_TCP, TCP_NODELAY, &NoDelay, sizeof(NoDelay)) < 0) {
        std::cerr << "Could not set TCP_NODELAY: " << std::strerror(errno) << '\n';
        return;
    }

    timeval Timeout{5, 0};
    if ((setsockopt(m_Socket, SOL_SOCKET, SO_RCVTIMEO, &Timeout, sizeof(Timeout)) < 0) ||
        (setsockopt(m_Socket, SOL_SOCKET, SO_SNDTIMEO, &Timeout, sizeof(Timeout)) < 0)) {
        std::cerr << "Could not set client socket timeout: " << std::strerror(errno) << '\n';
        return;
    }

    PacketReader Reader;

    // 读取客户端发送的第一个数据包（握手数据包）
    const auto Packet = Reader.ReadBlocking(m_Socket);
    if (Packet == std::nullopt || (Packet->Id != ServerboundHandshake)) { return; }
    const auto Handshake = ParseHandshake(Packet->Payload);
    if (Handshake == std::nullopt) { return; }

    if (Handshake->Intent == HandshakeIntent::Status) {
        HandleStatus();
        return;  // 服务器列表查询状态完成自动释放连接
    }

    if (Handshake->ClientProtocol != ProtocolVersion) { return; }
    PlayerProfile Profile{};
    if (!HandleLogin(Profile)) { return; }
    if (!HandleConfiguration()) { return; }
    PlaySession Session(m_Socket, *m_World, *m_Players, *m_Game, std::move(Profile), *m_Packets);
    Session.Run();
}
