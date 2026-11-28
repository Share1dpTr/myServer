// Protocol.cpp

// Implements the Minecraft packet framing and per-client protocol state machine

#include "Protocol.h"

#include "ConfigurationData.h"
#include "Protocol/ChunkDataSerializer.h"
#include "Protocol/PacketDecoding.h"
#include "Protocol/PacketEncoding.h"
#include "Protocol/PlayPacketEncoder.h"
#include "Protocol/PlayerActionDecoder.h"
#include "Protocol/PlayerMovementDecoder.h"
#include "World/ChunkCoordinates.h"
#include "World/FlatWorld.h"
#include "World/World.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

using PacketDecoding::ReadString;
using PacketDecoding::ReadVarInt;
using PacketEncoding::AppendVarInt;

constexpr std::uint32_t MaxPacketSize          = 1024 * 1024;
constexpr std::size_t   MaxServerAddressLength = 255;
constexpr std::size_t   MaxUsernameLength      = 16;
constexpr std::size_t   MaxLocaleLength        = 16;
constexpr std::size_t   MaxBrandNameLength     = 64;

constexpr std::uint32_t ServerboundLoginStart        = 0x00;
constexpr std::uint32_t ServerboundLoginAcknowledged = 0x03;

constexpr std::uint32_t ServerboundHandshake     = 0x00;
constexpr std::uint32_t ServerboundStatusRequest = 0x00;
constexpr std::uint32_t ServerboundPingRequest   = 0x01;

constexpr std::uint32_t ClientboundStatusResponse = 0x00;
constexpr std::uint32_t ClientboundPong           = 0x01;
constexpr std::uint32_t ClientboundLoginSuccess   = 0x02;

constexpr std::uint32_t ServerboundConfigurationSettings      = 0x00;  // 客户端向服务器发送配置设置数据包
constexpr std::uint32_t ServerboundConfigurationCustomPayload = 0x02;
constexpr std::uint32_t ServerboundSelectKnownPacks           = 0x07;  // 客户端向服务器发送已知资源包选择数据包
constexpr std::uint32_t ServerboundFinishConfiguration        = 0x03;  // 客户端向服务器发送配置完成数据包

constexpr std::uint32_t ServerboundTeleportConfirm    = 0x00;
constexpr std::uint32_t ServerboundChunkBatchReceived = 0x0a;
constexpr std::uint32_t ServerboundKeepAlive          = 0x1b;
constexpr std::uint32_t ServerboundPlayerLoaded       = 0x2b;

constexpr std::int32_t  ViewDistance      = 8;  // 初始视距，以区块为单位。
constexpr std::uint32_t InitialTeleportId = 1;

using Clock                             = std::chrono::steady_clock;
constexpr auto KeepAliveInterval        = std::chrono::seconds(15);
constexpr auto KeepAliveResponseTimeout = std::chrono::seconds(30);
constexpr auto PlayPacketReadTimeout    = std::chrono::seconds(5);

bool ReadBoolean(const std::vector<std::uint8_t>& a_Input, std::size_t& a_Offset) {
    if (a_Offset >= a_Input.size()) { return false; }
    return a_Input[a_Offset++] <= 1;
}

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
            if (errno == EINTR) {
                continue;  // 如果调用被中断，则继续读取。
            }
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

bool IsValidUsername(std::string_view a_Username) {
    return !a_Username.empty() && (a_Username.size() <= MaxUsernameLength) && std::all_of(a_Username.begin(), a_Username.end(), [](char Character) {
        return ((Character >= 'a') && (Character <= 'z')) || ((Character >= 'A') && (Character <= 'Z')) ||
               ((Character >= '0') && (Character <= '9')) || (Character == '_');
    });
}

bool CanReachBlock(const PlayerPose& a_Pose, Protocol774::BlockPosition a_Block) {
    constexpr double EyeHeight     = 1.62;
    constexpr double CreativeReach = 5.0;

    // 取玩家眼睛到目标方块包围盒最近点的距离。
    const auto DistanceToAxis = [](double a_Eye, double a_BlockStart) { return a_Eye - std::clamp(a_Eye, a_BlockStart, a_BlockStart + 1.0); };
    const auto Dx             = DistanceToAxis(a_Pose.X, a_Block.X);
    const auto Dy             = DistanceToAxis(a_Pose.Y + EyeHeight, a_Block.Y);
    const auto Dz             = DistanceToAxis(a_Pose.Z, a_Block.Z);
    return (Dx * Dx + Dy * Dy + Dz * Dz) <= CreativeReach * CreativeReach;
}

}  // namespace

Protocol::Protocol(int                                      a_Socket,
                   std::string                              a_StatusResponse,
                   std::shared_ptr<const ConfigurationData> a_ConfigurationData,
                   std::shared_ptr<World>                   a_World)
    : m_Socket(a_Socket),
      m_State(State::Handshaking),
      m_StatusResponse(std::move(a_StatusResponse)),
      m_ConfigurationData(std::move(a_ConfigurationData)),
      m_World(std::move(a_World)),
      m_Session() {}

Protocol::~Protocol() {
    if (m_Socket >= 0) { close(m_Socket); }
}

bool Protocol::ReadPlayBytes(std::uint8_t* a_Data, std::size_t a_Size, Clock::time_point& a_PacketDeadline, KeepAliveState& a_KeepAlive) {
    // 发送新批次后会返回循环顶部，重新读取确认截止时间。
    const auto& ChunkBatches = m_Session.ChunkBatches;
    while (true) {
        const auto Now = Clock::now();
        if (Now >= a_PacketDeadline) { return false; }

        const auto ChunkAckDeadline = ChunkBatches.AcknowledgmentDeadline();
        if (Now >= ChunkAckDeadline) {
            std::cerr << "Chunk batch acknowledgment timed out for " << m_Session.Username << '\n';
            return false;
        }
        if (a_Size == 0) { return true; }

        // 每次读取前检查心跳，即使套接字一直可读也会按时处理。
        if (Now >= a_KeepAlive.Deadline) {
            if (a_KeepAlive.PendingId) { return false; }

            const auto Id = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Now.time_since_epoch()).count());
            if (!SendPacket(Protocol774::BuildKeepAlivePayload(Id))) { return false; }
            a_KeepAlive.PendingId = Id;
            a_KeepAlive.Deadline  = Clock::now() + KeepAliveResponseTimeout;
            continue;  // 操作完刷新时间
        }

        const auto NextBatchTime = ChunkBatches.NextBatchTime();
        if (Now >= NextBatchTime) {
            if (!SendChunkBatch(Now)) { return false; }
            continue;  // 操作完刷新时间
        }

        const auto BytesRead = recv(m_Socket, a_Data, a_Size, MSG_DONTWAIT);
        if (BytesRead > 0) {
            // 长度前缀和载荷从首字节起共用一个截止时间。
            if (a_PacketDeadline == Clock::time_point::max()) { a_PacketDeadline = Now + PlayPacketReadTimeout; }
            a_Data += BytesRead;
            a_Size -= static_cast<std::size_t>(BytesRead);
            continue;  // 操作完刷新时间
        }
        if (BytesRead == 0 /*TCP读到EOF*/) { return false; }
        if (errno == EINTR) { continue; }
        if ((errno != EAGAIN) && (errno != EWOULDBLOCK)) { return false; }

        // BytesRead == -1

        const auto WakeTime = std::min({a_PacketDeadline, a_KeepAlive.Deadline, NextBatchTime, ChunkAckDeadline});
        const auto WaitTime = std::chrono::ceil<std::chrono::milliseconds>(WakeTime - Clock::now());
        if (WaitTime.count() <= 0) { continue; }

        pollfd     SocketEvent{m_Socket, POLLIN, 0};
        const auto PollResult = poll(&SocketEvent, 1, static_cast<int>(WaitTime.count()));
        if ((PollResult < 0) && (errno != EINTR)) { return false; }
        if ((PollResult > 0) && ((SocketEvent.revents & (POLLERR | POLLNVAL)) != 0)) { return false; }
    }
}

bool Protocol::ReadPacket(std::vector<std::uint8_t>& a_Packet, KeepAliveState* a_KeepAlive) {
    auto       PacketDeadline = Clock::time_point::max();  // 一个包共用一个Deadline
    const auto ReadBytes      = [&](std::uint8_t* a_Data, std::size_t a_Size) {
        if (a_KeepAlive == nullptr) { return ReadExact(m_Socket, a_Data, a_Size); }

        return ReadPlayBytes(a_Data, a_Size, PacketDeadline, *a_KeepAlive);
    };

    // 逐字节读取长度前缀，最高位为 0 时停止，避免提前读取包体。
    std::array<std::uint8_t, PacketDecoding::MaxVarIntBytes> Prefix{};
    for (std::size_t Index = 0; Index < Prefix.size(); ++Index) {
        if (!ReadBytes(&Prefix[Index], 1)) { return false; }
        if ((Prefix[Index] & 0x80) == 0) {
            std::size_t   Offset = 0;
            std::uint32_t Length = 0;
            if (!ReadVarInt(std::span(Prefix).first(Index + 1), Offset, Length) || (Length == 0) || (Length > MaxPacketSize)) { return false; }
            a_Packet.resize(Length);
            return ReadBytes(a_Packet.data(), a_Packet.size());
        }
    }
    return false;
}

bool Protocol::SendPacket(const std::vector<std::uint8_t>& a_Payload) {
    std::vector<std::uint8_t> Packet;
    Packet.reserve(a_Payload.size() + 5);
    AppendVarInt(Packet, static_cast<std::uint32_t>(a_Payload.size()));
    Packet.insert(Packet.end(), a_Payload.begin(), a_Payload.end());
    return SendExact(m_Socket, Packet.data(), Packet.size());
}

bool Protocol::ParseHandshake(const std::vector<std::uint8_t>& a_Packet, std::uint32_t& a_ClientProtocol) {
    // Minecraft 握手数据包格式：
    // [Packet ID: VarInt = 0]
    // [Protocol Version: VarInt] Minecraft 1.21.11 使用协议号 774。
    // ![Server Address: String = VarInt 长度 + UTF-8 字节] 用户填写的服务器地址，长度最大为 255 字节
    // ![Server Port: Unsigned Short = 2 字节，大端] 默认端口 25565
    // [Next State: VarInt]   // 1 = status（查状态），2 = login（登录）

    std::size_t      Offset    = 0;
    std::uint32_t    PacketId  = 0;
    std::uint32_t    NextState = 0;
    std::uint16_t    Port      = 0;
    std::string_view Address;

    // 跳过地址字符串和端口
    if (!ReadVarInt(a_Packet, Offset, PacketId) || (PacketId != ServerboundHandshake) || !ReadVarInt(a_Packet, Offset, a_ClientProtocol) ||
        !ReadString(a_Packet, Offset, MaxServerAddressLength, Address) || !PacketDecoding::ReadBigEndian(a_Packet, Offset, Port) ||
        !ReadVarInt(a_Packet, Offset, NextState) || (Offset != a_Packet.size())) {
        return false;
    }

    switch (NextState) {
        case 1: m_State = State::Status; return true;

        case 2: m_State = State::Login; return true;

        default: return false;
    }
}

bool Protocol::SendStatusResponse() {
    std::vector<std::uint8_t> Payload;
    Payload.reserve(m_StatusResponse.size() + 6);
    AppendVarInt(Payload, ClientboundStatusResponse);
    AppendVarInt(Payload, static_cast<std::uint32_t>(m_StatusResponse.size()));       // JSON 字节数: VarInt.
    Payload.insert(Payload.end(), m_StatusResponse.begin(), m_StatusResponse.end());  // JSON 字节载荷.
    return SendPacket(Payload);
}

/**
 * @brief 处理客户端的状态请求和 Ping 请求。
 *
 * 服务器目录刷新时，客户端会发送状态请求数据包，服务器返回状态响应 JSON 字符串；
 * 当客户端在状态界面点击「Ping」按钮时，客户端会发送 Ping
 */
void Protocol::HandleStatus() {
    std::vector<std::uint8_t> Packet;
    while (ReadPacket(Packet)) {
        std::size_t   Offset   = 0;
        std::uint32_t PacketId = 0;
        if (!ReadVarInt(Packet, Offset, PacketId)) { return; }

        if ((PacketId == ServerboundStatusRequest) && (Offset == Packet.size())) {
            if (!SendStatusResponse()) { return; }
        } else if ((PacketId == ServerboundPingRequest) && (Packet.size() == Offset + sizeof(std::uint64_t))) {
            // 处理 Ping 请求数据包，并将客户端的 8 字节时间戳原样回传。
            std::vector<std::uint8_t> Pong;
            AppendVarInt(Pong, ClientboundPong);
            Pong.insert(Pong.end(), Packet.begin() + static_cast<std::ptrdiff_t>(Offset), Packet.end());
            SendPacket(Pong);
            return;
        } else {
            return;
        }
    }
}

bool Protocol::ParseLoginStart(const std::vector<std::uint8_t>& a_Packet, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID) {
    std::size_t      Offset   = 0;
    std::uint32_t    PacketId = 0;
    std::string_view Username;

    //   [包 ID: 0x00]
    //   [用户名长度]
    //   [用户名]
    //   [16 字节 UUID]

    if (!ReadVarInt(a_Packet, Offset, PacketId) || (PacketId != ServerboundLoginStart) ||
        !ReadString(a_Packet, Offset, MaxUsernameLength, Username) || !IsValidUsername(Username) ||
        (a_Packet.size() - Offset != a_PlayerUUID.size())) {
        //! 这里暂时不检查UID，直接赋值
        return false;
    }

    a_Username.assign(Username);
    std::copy_n(a_Packet.begin() + static_cast<std::ptrdiff_t>(Offset), a_PlayerUUID.size(), a_PlayerUUID.begin());
    return true;
}

bool Protocol::SendLoginSuccess(const std::string& a_Username, const std::array<std::uint8_t, 16>& a_PlayerUUID) {
    std::vector<std::uint8_t> Payload;
    std::uint32_t             LoginSuccessProfilePropertyCount = 0;
    Payload.reserve(a_Username.size() + a_PlayerUUID.size() + 8);
    AppendVarInt(Payload, ClientboundLoginSuccess);
    Payload.insert(Payload.end(), a_PlayerUUID.begin(), a_PlayerUUID.end());
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_Username.size()));
    Payload.insert(Payload.end(), a_Username.begin(), a_Username.end());
    AppendVarInt(Payload, LoginSuccessProfilePropertyCount);  // No profile properties in offline mode.
    return SendPacket(Payload);
}

bool Protocol::IsLoginAcknowledged(const std::vector<std::uint8_t>& a_Packet) {
    std::size_t   Offset   = 0;
    std::uint32_t PacketId = 0;
    return ReadVarInt(a_Packet, Offset, PacketId) && (PacketId == ServerboundLoginAcknowledged) && (Offset == a_Packet.size());
}

void Protocol::HandleLogin() {
    std::vector<std::uint8_t>    Packet;
    std::array<std::uint8_t, 16> PlayerUUID{};
    std::string                  Username;

    if (!ReadPacket(Packet) || !ParseLoginStart(Packet, Username, PlayerUUID) || !SendLoginSuccess(Username, PlayerUUID)) { return; }

    // Login Success 后客户端会发送 Login Acknowledged。
    if (!ReadPacket(Packet) || !IsLoginAcknowledged(Packet)) { return; }

    m_Session.Username   = std::move(Username);
    m_Session.PlayerUUID = PlayerUUID;
    m_State              = State::Configuration;
}

bool Protocol::IsConfigurationSettings(const std::vector<std::uint8_t>& a_Packet) {
    // Minecraft 配置设置数据包格式：
    // [Packet ID: VarInt = 0x00]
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
    std::uint32_t    PacketId       = 0;
    std::uint32_t    ChatMode       = 0;
    std::uint32_t    MainHand       = 0;
    std::uint32_t    ParticleStatus = 0;
    std::string_view Locale;

    if (!ReadVarInt(a_Packet, Offset, PacketId) || (PacketId != ServerboundConfigurationSettings) ||
        !ReadString(a_Packet, Offset, MaxLocaleLength, Locale) || (Offset >= a_Packet.size())) {
        return false;
    }

    ++Offset;  // TODO:跳过视距设置
    if (!ReadVarInt(a_Packet, Offset, ChatMode) || !ReadBoolean(a_Packet, Offset) || (Offset >= a_Packet.size())) { return false; }

    ++Offset;  // TODO:跳过显示的皮肤部件设置
    if (!ReadVarInt(a_Packet, Offset, MainHand) || !ReadBoolean(a_Packet, Offset) || !ReadBoolean(a_Packet, Offset) ||
        !ReadVarInt(a_Packet, Offset, ParticleStatus)) {
        return false;
    }

    return (ChatMode <= 2) && (MainHand <= 1) && (ParticleStatus <= 2) && (Offset == a_Packet.size());
}

bool Protocol::IsConfigurationBrandPayload(const std::vector<std::uint8_t>& a_Packet) {
    static constexpr std::string_view BrandChannel = "minecraft:brand";

    std::size_t      Offset   = 0;
    std::uint32_t    PacketId = 0;
    std::string_view Channel;
    std::string_view Brand;
    return ReadVarInt(a_Packet, Offset, PacketId) && (PacketId == ServerboundConfigurationCustomPayload) &&
           ReadString(a_Packet, Offset, BrandChannel.size(), Channel) && (Channel == BrandChannel) &&
           ReadString(a_Packet, Offset, MaxBrandNameLength, Brand) && (Offset == a_Packet.size());
}

bool Protocol::IsFinishConfigurationAcknowledged(const std::vector<std::uint8_t>& a_Packet) {
    std::size_t   Offset   = 0;
    std::uint32_t PacketId = 0;
    return ReadVarInt(a_Packet, Offset, PacketId) && (PacketId == ServerboundFinishConfiguration) && (Offset == a_Packet.size());
}

void Protocol::HandleConfiguration() {
    if (m_ConfigurationData == nullptr || !SendPacket(m_ConfigurationData->GetFeatureFlagsPacket()) ||
        !SendPacket(m_ConfigurationData->GetSelectKnownPacksPacket())) {
        return;
    }

    std::vector<std::uint8_t> Packet;
    bool                      ReceivedKnownPacksResponse = false;  // 是否收到客户端的已知资源包选择响应。

    while (ReadPacket(Packet)) {
        std::size_t   Offset   = 0;
        std::uint32_t PacketId = 0;

        if (!ReadVarInt(Packet, Offset, PacketId)) { return; }

        if (PacketId == ServerboundConfigurationSettings) {
            if (!IsConfigurationSettings(Packet)) { return; }
        } else if (PacketId == ServerboundConfigurationCustomPayload) {
            if (!IsConfigurationBrandPayload(Packet)) {
                std::cerr << "Client sent an invalid Configuration brand payload.\n";
                return;
            }
        } else if (PacketId == ServerboundSelectKnownPacks) {
            if (!m_ConfigurationData->IsKnownPacksResponse(Packet)) {
                std::cerr << "Client sent an invalid Select Known Packs response.\n";
                return;
            }
            ReceivedKnownPacksResponse = true;
            break;
        } else {
            return;
        }
    }

    if (!ReceivedKnownPacksResponse) { return; }
    for (const auto& RegistryPacket : m_ConfigurationData->GetRegistryDataPackets()) {
        if (!SendPacket(RegistryPacket)) { return; }
    }
    if (!SendPacket(m_ConfigurationData->GetTagsPacket()) || !SendPacket(m_ConfigurationData->GetFinishConfigurationPacket())) { return; }

    if (!ReadPacket(Packet) || !IsFinishConfigurationAcknowledged(Packet)) { return; }

    m_State = State::Play;
}

void Protocol::HandlePlay() {
    if (!SendPlayInitialization() || !UpdateChunkView(FlatWorld::SpawnChunk)) { return; }
    RunPlayLoop();
}

bool Protocol::SendPlayInitialization() {
    // 水平坐标加半格，让玩家出现在出生方块的中心。
    m_Session.Pose              = {FlatWorld::SpawnX + 0.5, FlatWorld::SpawnY, FlatWorld::SpawnZ + 0.5};
    m_Session.PendingTeleportId = InitialTeleportId;
    const auto& Pose            = m_Session.Pose;

    return SendPacket(Protocol774::BuildPlayLoginPayload(static_cast<std::uint32_t>(ViewDistance))) &&
           SendPacket(Protocol774::BuildCreativeAbilitiesPayload()) &&
           SendPacket(Protocol774::BuildPlayerPositionPayload(*m_Session.PendingTeleportId, Pose.X, Pose.Y, Pose.Z)) &&
           SendPacket(Protocol774::BuildSpawnPositionPayload(FlatWorld::SpawnX, FlatWorld::SpawnY, FlatWorld::SpawnZ)) &&
           SendPacket(Protocol774::BuildStartWaitingForLevelChunksPayload());
}

bool Protocol::UpdateChunkView(ChunkCoordinates a_Center) {
    if (!SendPacket(Protocol774::BuildViewPositionPayload(a_Center.X, a_Center.Z))) { return false; }

    // 优先考虑中心，再按 Z、X 顺序补齐视区。
    constexpr auto                ChunkDiameter = ViewDistance * 2 + 1;
    std::vector<ChunkCoordinates> VisibleChunks;

    VisibleChunks.reserve(static_cast<std::size_t>(ChunkDiameter * ChunkDiameter));
    VisibleChunks.push_back(a_Center);

    for (std::int32_t OffsetZ = -ViewDistance; OffsetZ <= ViewDistance; ++OffsetZ) {
        for (std::int32_t OffsetX = -ViewDistance; OffsetX <= ViewDistance; ++OffsetX) {
            const ChunkCoordinates Coordinates{a_Center.X + OffsetX, a_Center.Z + OffsetZ};

            if (Coordinates == a_Center) { continue; }
            VisibleChunks.push_back(Coordinates);
        }
    }

    // 卸载超出范围的区块
    for (const auto& Chunk : m_Session.SentChunks) {
        if (std::ranges::find(VisibleChunks, Chunk) != VisibleChunks.end()) { continue; }
        if (!SendPacket(Protocol774::BuildUnloadChunkPayload(Chunk.X, Chunk.Z))) { return false; }
    }

    // 用最新视区重建待发队列，离开视区的未发送区块直接丢弃。
    std::erase_if(m_Session.SentChunks, [&](const auto& Chunk) { return std::ranges::find(VisibleChunks, Chunk) == VisibleChunks.end(); });
    std::erase_if(VisibleChunks, [&](const auto& Chunk) { return std::ranges::find(m_Session.SentChunks, Chunk) != m_Session.SentChunks.end(); });

    m_Session.ChunkBatches.SetPendingChunks(std::move(VisibleChunks));
    m_Session.ViewCenter = a_Center;
    return true;
}

bool Protocol::SendChunkBatch(Clock::time_point a_StartedAt) {
    const auto Chunks = m_Session.ChunkBatches.DueBatch(a_StartedAt);
    if (Chunks.empty()) { return true; }
    if (!SendPacket(Protocol774::BuildChunkBatchStartPayload())) { return false; }

    for (const auto& Coordinates : Chunks) {
        const auto Chunk = m_World->GetChunkSnapshot(Coordinates);
        if (!SendPacket(Protocol774::SerializeChunk(Chunk))) { return false; }
        m_Session.SentChunks.push_back(Coordinates);
    }
    if (!SendPacket(Protocol774::BuildChunkBatchFinishedPayload(static_cast<std::uint32_t>(Chunks.size())))) { return false; }

    m_Session.ChunkBatches.MarkBatchSent(Chunks.size(), a_StartedAt, Clock::now());
    return true;
}

bool Protocol::HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload) {
    std::size_t Offset               = 0;
    float       DesiredChunksPerTick = 0.0F;
    if (!PacketDecoding::ReadFloat32(a_Payload, Offset, DesiredChunksPerTick) || (Offset != a_Payload.size()) ||
        !std::isfinite(DesiredChunksPerTick) || (DesiredChunksPerTick <= 0.0F)) {
        return false;
    }

    m_Session.ChunkBatches.Acknowledge(DesiredChunksPerTick);
    return true;
}

bool Protocol::HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload) {
    const auto Pose = Protocol774::DecodePlayerMovement(a_PacketId, a_Payload, m_Session.Pose);
    if (Pose == std::nullopt) { return false; }
    if (m_Session.PendingTeleportId) { return true; }

    m_Session.Pose = *Pose;

    const auto Center = ChunkFromPosition(Pose->X, Pose->Z);
    return (Center == m_Session.ViewCenter) || UpdateChunkView(Center);
}

bool Protocol::HandlePlayerAction(std::span<const std::uint8_t> a_Payload) {
    using Protocol774::PlayerActionType;

    const auto Action = Protocol774::DecodePlayerAction(a_Payload);
    if (Action == std::nullopt) { return false; }
    if (Action->Type > PlayerActionType::StopDestroyBlock) { return true; }  //! 暂时不处理破坏方块以外的工作

    const auto             Position = Action->Position;
    const ChunkCoordinates Chunk{SplitBlockCoordinate(Position.X).Chunk, SplitBlockCoordinate(Position.Z).Chunk};

    if (std::ranges::find(m_Session.SentChunks, Chunk) != m_Session.SentChunks.end()) {
        std::optional<BlockType> State;
        const bool               CanBreak =
            (Action->Type == PlayerActionType::StartDestroyBlock) && !m_Session.PendingTeleportId && CanReachBlock(m_Session.Pose, Position);

        if (CanBreak && m_World->SetBlock(Position.X, Position.Y, Position.Z, BlockType::Air)) {
            State = BlockType::Air;
        } else {
            State = m_World->GetBlock(Position.X, Position.Y, Position.Z);
        }

        // 先交付服务端状态，再确认操作序号，让客户端正确结束方块预测。
        if (State && !SendPacket(Protocol774::BuildBlockUpdatePayload(Position, *State))) { return false; }
    }

    return SendPacket(Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

void Protocol::RunPlayLoop() {
    KeepAliveState            KeepAlive{Clock::now() + KeepAliveInterval, std::nullopt};
    std::vector<std::uint8_t> Packet;

    while (ReadPacket(Packet, &KeepAlive)) {
        std::size_t   Offset   = 0;
        std::uint32_t PacketId = 0;

        if (!ReadVarInt(Packet, Offset, PacketId)) { return; }

        if (PacketId == ServerboundTeleportConfirm) {
            // 只有确认当前待处理的传送，才开始接受移动更新。
            std::uint32_t TeleportId = 0;

            if (!ReadVarInt(Packet, Offset, TeleportId) || (Offset != Packet.size()) || (m_Session.PendingTeleportId != TeleportId)) { return; }
            m_Session.PendingTeleportId.reset();
        } else if ((PacketId >= Protocol774::ServerboundMovePlayerPosition) && (PacketId <= Protocol774::ServerboundMovePlayerStatusOnly)) {
            if (!HandlePlayerMovement(PacketId, std::span<const std::uint8_t>(Packet).subspan(Offset))) { return; }
        } else if (PacketId == ServerboundKeepAlive) {
            // 只有收到预期心跳 ID 时才重新安排下一次心跳。
            std::uint64_t KeepAliveId = 0;
            if (!KeepAlive.PendingId || !PacketDecoding::ReadBigEndian(Packet, Offset, KeepAliveId) || (Offset != Packet.size())) { continue; }

            const auto Now = Clock::now();
            if (Now >= KeepAlive.Deadline) { return; }
            if (KeepAliveId == *KeepAlive.PendingId) {
                KeepAlive.PendingId.reset();
                KeepAlive.Deadline = Now + KeepAliveInterval;
            }
        } else if (PacketId == ServerboundChunkBatchReceived) {
            // 客户端发给服务端的区块批次确认包，接下来希望按每Tick X 个区块的速率发送
            if (!HandleChunkBatchReceived(std::span<const std::uint8_t>(Packet).subspan(Offset))) { return; }
        } else if (PacketId == Protocol774::ServerboundPlayerAction) {
            if (!HandlePlayerAction(std::span<const std::uint8_t>(Packet).subspan(Offset))) { return; }
        } else if ((PacketId == ServerboundPlayerLoaded) && (Offset != Packet.size())) {
            // 玩家加载完成包不应携带额外数据。
            return;
        }
    }
}

void Protocol::Handle() {
    timeval Timeout{5, 0};
    if ((setsockopt(m_Socket, SOL_SOCKET, SO_RCVTIMEO, &Timeout, sizeof(Timeout)) < 0) ||
        (setsockopt(m_Socket, SOL_SOCKET, SO_SNDTIMEO, &Timeout, sizeof(Timeout)) < 0)) {
        std::cerr << "Could not set client socket timeout: " << std::strerror(errno) << '\n';
        return;
    }

    std::vector<std::uint8_t> Packet;
    std::uint32_t             ClientProtocol = 0;

    // 读取客户端发送的第一个数据包（握手数据包）
    if (!ReadPacket(Packet) || !ParseHandshake(Packet, ClientProtocol)) { return; }

    if (m_State == State::Status) {
        HandleStatus();
    } else if (m_State == State::Login) {
        if (ClientProtocol != ProtocolVersion) { return; }
        HandleLogin();
        if (m_State == State::Configuration) { HandleConfiguration(); }
    } else if (m_State == State::Configuration) {
        //! 此阶段暂时不做登录验证，所以直接构造Configuration包可以跳过登录验证
        HandleConfiguration();
    }

    if (m_State == State::Play) { HandlePlay(); }
}
