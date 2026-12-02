// Protocol.cpp

// Implements the Minecraft packet framing and per-client protocol state machine

#include "Protocol.h"

#include "ConfigurationData.h"
#include "Game/BlockInteraction.h"
#include "Protocol/ChunkDataSerializer.h"
#include "Protocol/CreativeInventoryDecoder.h"
#include "Protocol/PacketDecoding.h"
#include "Protocol/PacketEncoding.h"
#include "Protocol/PacketReader.h"
#include "Protocol/PlayPacketEncoder.h"
#include "Protocol/PlayerActionDecoder.h"
#include "Protocol/PlayerEntityEncoder.h"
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
#include <sys/eventfd.h>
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

constexpr std::uint32_t ServerboundConfigurationSettings      = 0x00;  // 客户端向服务器发送配置设置数据包
constexpr std::uint32_t ServerboundConfigurationCustomPayload = 0x02;
constexpr std::uint32_t ServerboundSelectKnownPacks           = 0x07;  // 客户端向服务器发送已知资源包选择数据包
constexpr std::uint32_t ServerboundFinishConfiguration        = 0x03;  // 客户端向服务器发送配置完成数据包

constexpr std::uint32_t ServerboundTeleportConfirm    = 0x00;
constexpr std::uint32_t ServerboundChunkBatchReceived = 0x0a;
constexpr std::uint32_t ServerboundKeepAlive          = 0x1b;
constexpr std::uint32_t ServerboundPlayerLoaded       = 0x2b;

constexpr std::uint32_t InitialTeleportId = 1;

using Clock                             = std::chrono::steady_clock;
constexpr auto KeepAliveInterval        = std::chrono::seconds(15);
constexpr auto KeepAliveResponseTimeout = std::chrono::seconds(30);
constexpr auto PlayPacketReadTimeout    = std::chrono::seconds(5);
constexpr auto PlayerSyncInterval       = std::chrono::milliseconds(50);

bool ReadBoolean(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset) {
    if (a_Offset >= a_Input.size()) { return false; }
    return a_Input[a_Offset++] <= 1;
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

}  // namespace

class Protocol::BlockUpdateSignal final : public BlockUpdateSubscription::Wakeup {
   public:
    BlockUpdateSignal() = default;
    ~BlockUpdateSignal() override {
        if (m_Fd >= 0) { close(m_Fd); }
    }
    BlockUpdateSignal(const BlockUpdateSignal&)            = delete;
    BlockUpdateSignal& operator=(const BlockUpdateSignal&) = delete;

    [[nodiscard]] int Fd() const { return m_Fd; }

    void Notify() noexcept override {
        while (eventfd_write(m_Fd, 1) < 0 && errno == EINTR) {}
        // EAGAIN 表示计数器已满，poll 已经能看到可读事件。
    }

    [[nodiscard]] bool Consume() const {
        eventfd_t Count;
        while (eventfd_read(m_Fd, &Count) < 0) {
            if (errno != EINTR) { return errno == EAGAIN; }
        }
        return true;
    }

   private:
    const int m_Fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
};

Protocol::Protocol(int                                      a_Socket,
                   std::string                              a_StatusResponse,
                   std::shared_ptr<const ConfigurationData> a_ConfigurationData,
                   std::shared_ptr<World>                   a_World,
                   std::shared_ptr<PlayerRegistry>          a_Players)
    : m_Socket(a_Socket),
      m_StatusResponse(std::move(a_StatusResponse)),
      m_ConfigurationData(std::move(a_ConfigurationData)),
      m_World(std::move(a_World)),
      m_Players(std::move(a_Players)),
      m_Session() {}

Protocol::~Protocol() {
    if (m_Session.EntityId) { m_Players->Remove(*m_Session.EntityId); }
    if (m_Socket >= 0) { close(m_Socket); }
}

bool Protocol::CheckPlayReadDeadlines(Clock::time_point a_Now, Clock::time_point a_PacketDeadline) const {
    if (a_Now >= a_PacketDeadline) { return false; }
    if (a_Now >= m_Session.View.AcknowledgmentDeadline()) {
        std::cerr << "Chunk batch acknowledgment timed out for " << m_Session.Username << '\n';
        return false;
    }
    return true;
}

// 检测心跳并向客户端发送区块
Protocol::PlayTaskResult Protocol::RunDuePlayTask(Clock::time_point a_Now, KeepAliveState& a_KeepAlive) {
    if (a_Now >= a_KeepAlive.Deadline) {
        if (a_KeepAlive.PendingId) { return PlayTaskResult::Failed; }
        // 尚未发送过包时候PendingId == std::nullopt, Deadline == max()

        const auto Id = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(a_Now.time_since_epoch()).count());

        if (!SendPacket(Protocol774::BuildKeepAlivePayload(Id))) { return PlayTaskResult::Failed; }
        a_KeepAlive.PendingId = Id;
        a_KeepAlive.Deadline  = Clock::now() + KeepAliveResponseTimeout;
        return PlayTaskResult::Sent;
    }

    if (a_Now >= m_Session.View.NextBatchTime()) { return SendChunkBatch(a_Now) ? PlayTaskResult::Sent : PlayTaskResult::Failed; }
    return PlayTaskResult::Idle;  // Do nothing
}

Clock::time_point Protocol::NextPlayWakeTime(Clock::time_point a_PacketDeadline, const KeepAliveState& a_KeepAlive) const {
    const auto& View       = m_Session.View;
    const auto  PlayerSync = IsPlayerReady() ? m_NextPlayerSync : Clock::time_point::max();
    return std::min({a_PacketDeadline, a_KeepAlive.Deadline, View.NextBatchTime(), View.AcknowledgmentDeadline(), PlayerSync});
}

bool Protocol::SendPacket(const std::vector<std::uint8_t>& a_Payload) {
    std::vector<std::uint8_t> Packet;
    Packet.reserve(a_Payload.size() + 5);
    AppendVarInt(Packet, static_cast<std::uint32_t>(a_Payload.size()));
    Packet.insert(Packet.end(), a_Payload.begin(), a_Payload.end());
    return SendExact(m_Socket, Packet.data(), Packet.size());
}

std::optional<Protocol::HandshakeInfo> Protocol::ParseHandshake(std::span<const std::uint8_t> a_Payload) {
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
    PacketReader Reader;
    while (const auto Packet = Reader.ReadBlocking(m_Socket)) {
        if ((Packet->Id == ServerboundStatusRequest) && Packet->Payload.empty()) {
            if (!SendStatusResponse()) { return; }
        } else if ((Packet->Id == ServerboundPingRequest) && (Packet->Payload.size() == sizeof(std::uint64_t))) {
            // 处理 Ping 请求数据包，并将客户端的 8 字节时间戳原样回传。
            std::vector<std::uint8_t> Pong;
            AppendVarInt(Pong, ClientboundPong);
            Pong.insert(Pong.end(), Packet->Payload.begin(), Packet->Payload.end());
            SendPacket(Pong);
            return;
        } else {
            return;
        }
    }
}

bool Protocol::ParseLoginStart(std::span<const std::uint8_t> a_Payload, std::string& a_Username, std::array<std::uint8_t, 16>& a_PlayerUUID) {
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

bool Protocol::HandleLogin() {
    PacketReader                 Reader;
    std::array<std::uint8_t, 16> PlayerUUID{};
    std::string                  Username;

    if (const auto Start = Reader.ReadBlocking(m_Socket); !Start || (Start->Id != ServerboundLoginStart) ||
                                                          !ParseLoginStart(Start->Payload, Username, PlayerUUID) ||
                                                          !SendLoginSuccess(Username, PlayerUUID)) {
        return false;
    }

    // Login Success 后客户端会发送 Login Acknowledged。
    if (const auto Ack = Reader.ReadBlocking(m_Socket); !Ack || (Ack->Id != ServerboundLoginAcknowledged) || !Ack->Payload.empty()) { return false; }

    m_Session.Username   = std::move(Username);
    m_Session.PlayerUUID = PlayerUUID;
    return true;
}

bool Protocol::IsConfigurationSettings(std::span<const std::uint8_t> a_Payload) {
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

bool Protocol::IsConfigurationBrandPayload(std::span<const std::uint8_t> a_Payload) {
    static constexpr std::string_view BrandChannel = "minecraft:brand";

    std::size_t      Offset = 0;
    std::string_view Channel;
    std::string_view Brand;
    return ReadString(a_Payload, Offset, BrandChannel.size(), Channel) && (Channel == BrandChannel) &&
           ReadString(a_Payload, Offset, MaxBrandNameLength, Brand) && (Offset == a_Payload.size());
}

bool Protocol::HandleConfiguration() {
    if (m_ConfigurationData == nullptr || !SendPacket(m_ConfigurationData->GetFeatureFlagsPacket()) ||
        !SendPacket(m_ConfigurationData->GetSelectKnownPacksPacket())) {
        return false;
    }

    PacketReader Reader;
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
        if (!SendPacket(RegistryPacket)) { return false; }
    }
    if (!SendPacket(m_ConfigurationData->GetTagsPacket()) || !SendPacket(m_ConfigurationData->GetFinishConfigurationPacket())) { return false; }

    const auto Ack = Reader.ReadBlocking(m_Socket);
    return Ack && (Ack->Id == ServerboundFinishConfiguration) && Ack->Payload.empty();
}

void Protocol::HandlePlay() {
    m_Session.EntityId = m_Players->Register({m_Session.PlayerUUID, m_Session.Username});
    if (m_Session.EntityId == std::nullopt) { return; }

    m_BlockUpdateSignal = std::make_shared<BlockUpdateSignal>();
    if (m_BlockUpdateSignal->Fd() < 0) {
        std::cerr << "Could not create block update wake descriptor: " << std::strerror(errno) << '\n';
        return;
    }
    m_BlockUpdates = std::make_unique<BlockUpdateSubscription>(*m_World, m_BlockUpdateSignal);
    if (!SendPlayInitialization() || !UpdateChunkView(FlatWorld::SpawnChunk)) { return; }
    RunPlayLoop();
}

bool Protocol::SendPlayInitialization() {
    // 水平坐标加半格，让玩家出现在出生方块的中心。
    m_Session.Pose              = {FlatWorld::SpawnX + 0.5, FlatWorld::SpawnY, FlatWorld::SpawnZ + 0.5};
    m_Session.PendingTeleportId = InitialTeleportId;
    const auto& Pose            = m_Session.Pose;

    return SendPacket(Protocol774::BuildPlayLoginPayload(*m_Session.EntityId, static_cast<std::uint32_t>(ChunkView::ViewDistance))) &&
           SendPacket(Protocol774::BuildCreativeAbilitiesPayload()) &&
           SendPacket(Protocol774::BuildPlayerPositionPayload(*m_Session.PendingTeleportId, Pose.X, Pose.Y, Pose.Z)) &&
           SendPacket(Protocol774::BuildSpawnPositionPayload(FlatWorld::SpawnX, FlatWorld::SpawnY, FlatWorld::SpawnZ)) &&
           SendPacket(Protocol774::BuildStartWaitingForLevelChunksPayload());
}

bool Protocol::UpdateChunkView(ChunkCoordinates a_Center) {
    if (!SendPacket(Protocol774::BuildViewPositionPayload(a_Center.X, a_Center.Z))) { return false; }

    const auto UnloadedChunks = m_Session.View.MoveCenter(a_Center);
    m_BlockUpdates->ForgetChunks(UnloadedChunks);
    if (!UnloadedChunks.empty()) { m_SeenPlayerRevision.reset(); }  // 当视区移动导致区块被卸载时，强制下一轮重新计算“当前客户端应该看到哪些玩家”。
    for (const auto& Chunk : UnloadedChunks) {
        if (!SendPacket(Protocol774::BuildUnloadChunkPayload(Chunk.X, Chunk.Z))) { return false; }
    }
    return true;
}

bool Protocol::SendChunkBatch(Clock::time_point a_StartedAt) {
    auto&      View   = m_Session.View;
    const auto Chunks = View.DueBatch(a_StartedAt);
    if (Chunks.empty()) { return true; }
    if (!SendPacket(Protocol774::BuildChunkBatchStartPayload())) { return false; }

    for (const auto& Coordinates : Chunks) {
        const auto Chunk = m_World->GetChunkSnapshot(Coordinates, m_BlockUpdates.get());
        if (!SendPacket(Protocol774::SerializeChunk(Chunk))) { return false; }
    }
    if (!SendPacket(Protocol774::BuildChunkBatchFinishedPayload(static_cast<std::uint32_t>(Chunks.size())))) { return false; }

    View.MarkBatchSent(Chunks, a_StartedAt, Clock::now());
    m_SeenPlayerRevision.reset();
    return true;
}

bool Protocol::HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload) {
    std::size_t   Offset     = 0;
    std::uint32_t TeleportId = 0;
    if (!ReadVarInt(a_Payload, Offset, TeleportId) || (Offset != a_Payload.size()) || (m_Session.PendingTeleportId != TeleportId)) { return false; }

    // 确认当前待处理的传送后，才开始接受移动更新。
    // 确认后置空等待新的传送
    m_Session.PendingTeleportId.reset();
    PublishPlayerPose();
    return true;
}

bool Protocol::HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive) {
    std::size_t   Offset      = 0;
    std::uint64_t KeepAliveId = 0;
    if (!a_KeepAlive.PendingId || !PacketDecoding::ReadBigEndian(a_Payload, Offset, KeepAliveId) || (Offset != a_Payload.size())) { return true; }

    const auto Now = Clock::now();
    if (Now >= a_KeepAlive.Deadline) { return false; }
    if (KeepAliveId == *a_KeepAlive.PendingId) {
        // 服务端发出心跳包时，会把包里的 ID 存到 PendingId。客户端收到后，会在回复里原样带回这个 ID。
        // 确认心跳后置空ID表示本轮确认结束
        a_KeepAlive.PendingId.reset();
        a_KeepAlive.Deadline = Now + KeepAliveInterval;
    }
    return true;
}

bool Protocol::HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload) {
    std::size_t Offset               = 0;
    float       DesiredChunksPerTick = 0.0f;
    if (!PacketDecoding::ReadFloat32(a_Payload, Offset, DesiredChunksPerTick) || (Offset != a_Payload.size()) ||
        !std::isfinite(DesiredChunksPerTick) || (DesiredChunksPerTick <= 0.0f)) {
        return false;
    }

    m_Session.View.AcknowledgeBatch(DesiredChunksPerTick);
    return true;
}

bool Protocol::HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload) {
    const auto Pose = Protocol774::DecodePlayerMovement(a_PacketId, a_Payload, m_Session.Pose);
    if (Pose == std::nullopt) { return false; }
    if (m_Session.PendingTeleportId) { return true; }

    m_Session.Pose = *Pose;
    PublishPlayerPose();

    const auto Center = ChunkFromPosition(Pose->X, Pose->Z);
    return (m_Session.View.Center() == Center) || UpdateChunkView(Center);
}

bool Protocol::HandlePlayerAction(std::span<const std::uint8_t> a_Payload) {
    using Protocol774::PlayerActionType;

    const auto Action = Protocol774::DecodePlayerAction(a_Payload);
    if (Action == std::nullopt) { return false; }
    if (Action->Type > PlayerActionType::StopDestroyBlock) { return true; }  //! 暂时不处理破坏方块以外的工作

    const auto Position = Action->Position;
    if ((Action->Type == PlayerActionType::StartDestroyBlock) && !m_Session.PendingTeleportId && HasSentBlockChunk(Position)) {
        (void)BlockInteraction::TryBreakBlockInCreative(*m_World, m_Session.Pose, Position, m_BlockUpdates.get());
    }

    return SendCurrentBlockState(Position) && SendPacket(Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

bool Protocol::HandleSetCarriedItem(std::span<const std::uint8_t> a_Payload) {
    const auto Slot = Protocol774::DecodeCarriedSlot(a_Payload);
    if (Slot == std::nullopt) { return false; }
    m_Session.Hotbar.SelectedSlot = *Slot;
    return true;
}

bool Protocol::HandleSetCreativeSlot(std::span<const std::uint8_t> a_Payload) {
    const auto Update = Protocol774::DecodeCreativeSlot(a_Payload);
    if (Update == std::nullopt) { return false; }
    if (Update->HotbarIndex) { m_Session.Hotbar.Items[*Update->HotbarIndex] = Update->Item; }
    return true;
}

bool Protocol::HandleUseItemOn(std::span<const std::uint8_t> a_Payload) {
    const auto Action = Protocol774::DecodeUseItemOn(a_Payload);
    if (Action == std::nullopt) { return false; }

    const auto Clicked = Action->ClickedBlock;
    const auto Target  = BlockInteraction::PlacementTarget(Clicked, Action->Face);

    //! 这次仅处理左手放置方块的情况，右手放置方块和世界边界碰撞的情况暂时不处理
    if (!m_Session.PendingTeleportId && !Action->OffHand && !Action->WorldBorderHit && HasSentBlockChunk(Clicked) && HasSentBlockChunk(Target)) {
        const auto& Hotbar = m_Session.Hotbar;
        (void)BlockInteraction::TryPlaceBlockInCreative(*m_World, m_Session.Pose, Clicked, Target, Hotbar.Items[Hotbar.SelectedSlot],
                                                        m_BlockUpdates.get());
    }

    // 先发送点击位置和落点的权威状态，再确认序号，让客户端结束方块预测。
    return SendCurrentBlockState(Clicked) && SendCurrentBlockState(Target) && SendPacket(Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

bool Protocol::HasSentBlockChunk(BlockPosition a_Position) const {
    return m_Session.View.HasSentChunk({SplitBlockCoordinate(a_Position.X).Chunk, SplitBlockCoordinate(a_Position.Z).Chunk});
}

bool Protocol::SendCurrentBlockState(BlockPosition a_Position) {
    // 如果目标方块所在的区块还没有发送给客户端，就跳过它的方块状态同步，并把这次操作视为成功。
    if (!HasSentBlockChunk(a_Position)) { return true; }

    const auto State = m_World->GetBlock(a_Position.X, a_Position.Y, a_Position.Z);
    return State == std::nullopt || SendPacket(Protocol774::BuildBlockUpdatePayload(a_Position, *State));
}

bool Protocol::SendPendingBlockUpdates() {
    std::vector<BlockUpdateSubscription::Update> Updates;  // 待发送的区块位置和方块坐标
    if (!m_BlockUpdates->TakePending(Updates)) { return false; }

    for (const auto& Update : Updates) {
        if (!m_Session.View.HasSentChunk(Update.Chunk)) { continue; }

        // 发送世界当前的值，避免延迟处理的通知覆盖后续操作已回复的状态。

        const auto Position = Update.Position;  // 方块坐标
        const auto State    = m_World->GetBlock(Position.X, Position.Y, Position.Z);
        if (State && !SendPacket(Protocol774::BuildBlockUpdatePayload(Position, *State))) { return false; }
    }
    return true;
}

bool Protocol::IsPlayerReady() const {
    return m_Session.PlayerLoaded && !m_Session.PendingTeleportId;
}

void Protocol::PublishPlayerPose() {
    if (IsPlayerReady()) { m_Players->PublishPose(*m_Session.EntityId, m_Session.Pose); }
}

bool Protocol::SyncVisiblePlayers() {
    auto Snapshot = m_Players->SnapshotIfChanged(m_SeenPlayerRevision, *m_Session.EntityId);
    if (Snapshot == std::nullopt) { return true; }  // m_SeenPlayerRevision 未改变，说明没有新的玩家加入或离开视区，直接返回成功。
    m_SeenPlayerRevision = Snapshot->Revision;

    auto& Players = Snapshot->Players;

    // 移除不在客户端视区的玩家
    std::erase_if(Players, [this](const auto& a_Player) {
        const auto& Pose = a_Player.second.Pose;
        return !m_Session.View.HasSentChunk(ChunkFromPosition(Pose.X, Pose.Z));
    });

    // 先移除消失的实体，允许同一个 UUID 断线重连后使用新的实体 ID
    for (const auto& [EntityId, Player] : m_VisiblePlayers) {
        if (Players.contains(EntityId)) { continue; }
        if (!SendPacket(Protocol774::BuildRemovePlayerEntityPayload(EntityId)) ||
            !SendPacket(Protocol774::BuildRemovePlayerInfoPayload(Player.Profile.Uuid))) {
            return false;
        }
    }

    // 添加新出现的实体，或更新已存在实体的姿态
    for (const auto& [EntityId, Player] : Players) {
        const auto Previous = m_VisiblePlayers.find(EntityId);
        if (Previous == m_VisiblePlayers.end()) {
            // 客户端必须先收到与实体 UUID 对应的玩家资料。
            if (!SendPacket(Protocol774::BuildPlayerInfoPayload(Player.Profile)) ||
                !SendPacket(Protocol774::BuildSpawnPlayerPayload(EntityId, Player))) {
                return false;
            }
        } else if (Previous->second.Pose != Player.Pose) {
            if (!SendPacket(Protocol774::BuildPlayerMovementPayload(EntityId, Player.Pose))) { return false; }
            if ((Previous->second.Pose.Yaw != Player.Pose.Yaw) && !SendPacket(Protocol774::BuildPlayerHeadYawPayload(EntityId, Player.Pose.Yaw))) {
                return false;
            }
        }
    }
    m_VisiblePlayers = std::move(Players);
    return true;
}

bool Protocol::DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive) {
    switch (a_PacketId) {
        case ServerboundTeleportConfirm: return HandleTeleportConfirm(a_Payload);
        case ServerboundKeepAlive: return HandleKeepAliveResponse(a_Payload, a_KeepAlive);
        case ServerboundChunkBatchReceived: return HandleChunkBatchReceived(a_Payload);
        case Protocol774::ServerboundMovePlayerPosition:
        case Protocol774::ServerboundMovePlayerPositionLook:
        case Protocol774::ServerboundMovePlayerLook:
        case Protocol774::ServerboundMovePlayerStatusOnly: return HandlePlayerMovement(a_PacketId, a_Payload);
        case Protocol774::ServerboundPlayerAction: return HandlePlayerAction(a_Payload);
        case Protocol774::ServerboundSetCarriedItem: return HandleSetCarriedItem(a_Payload);
        case Protocol774::ServerboundSetCreativeSlot: return HandleSetCreativeSlot(a_Payload);
        case Protocol774::ServerboundUseItemOn: return HandleUseItemOn(a_Payload);
        case ServerboundPlayerLoaded:
            if (!a_Payload.empty()) { return false; }
            m_Session.PlayerLoaded = true;
            PublishPlayerPose();
            return true;
        default: return true;
    }
}

void Protocol::RunPlayLoop() {
    KeepAliveState KeepAlive{Clock::now() + KeepAliveInterval, std::nullopt};
    PacketReader   Reader;
    auto           PacketDeadline = Clock::time_point::max();

    while (true) {
        if (!CheckPlayReadDeadlines(Clock::now(), PacketDeadline)) { return; }

        const auto TaskResult = RunDuePlayTask(Clock::now(), KeepAlive);

        if (TaskResult == PlayTaskResult::Failed) { return; }
        if (TaskResult == PlayTaskResult::Sent) { continue; }

        if (!SendPendingBlockUpdates()) { return; }
        if (IsPlayerReady() && Clock::now() >= m_NextPlayerSync) {
            m_NextPlayerSync = Clock::now() + PlayerSyncInterval;
            if (!SyncVisiblePlayers()) { return; }
        }
        if (!CheckPlayReadDeadlines(Clock::now(), PacketDeadline)) { return; }

        switch (Reader.Read(m_Socket, MSG_DONTWAIT)) {
            case PacketReader::Result::Progress:
                // 同一包的长度前缀和包体共用从首字节起算的截止时间。
                if (PacketDeadline == Clock::time_point::max() /*从未发送过*/) { PacketDeadline = Clock::now() + PlayPacketReadTimeout; }
                continue;
            case PacketReader::Result::Complete: {
                if (!CheckPlayReadDeadlines(Clock::now(), PacketDeadline)) { return; }

                const auto Packet = Reader.TakePacket();

                if (Packet == std::nullopt || !DispatchPlayPacket(Packet->Id, Packet->Payload, KeepAlive)) { return; }
                PacketDeadline = Clock::time_point::max();
                continue;
            }
            case PacketReader::Result::Interrupted: continue;
            case PacketReader::Result::Failed: return;
            case PacketReader::Result::WouldBlock: break;
        }

        const auto WakeTime = NextPlayWakeTime(PacketDeadline, KeepAlive);
        const auto WaitTime = std::chrono::ceil<std::chrono::milliseconds>(WakeTime - Clock::now());
        if (WaitTime.count() <= 0) { continue; }

        // 等待套接字可读或 BlockUpdate 通知可读，或超时
        // 方块更新信号可能晚于队列消费到达，这里唤醒后立即消费了

        pollfd     Events[]{{m_Socket, POLLIN, 0}, {m_BlockUpdateSignal->Fd(), POLLIN, 0}};
        const auto PollResult = poll(Events, 2, static_cast<int>(WaitTime.count()));
        if ((PollResult < 0) && (errno != EINTR)) { return; }
        if ((PollResult > 0) && (((Events[0].revents | Events[1].revents) & (POLLERR | POLLNVAL)) != 0)) { return; }
        if (PollResult > 0 && (Events[1].revents & POLLIN) && !m_BlockUpdateSignal->Consume()) { return; }
    }
}

void Protocol::Handle() {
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
    if (!HandleLogin()) { return; }
    if (!HandleConfiguration()) { return; }
    HandlePlay();
}
