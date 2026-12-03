#include "PlaySession.h"

#include "../Game/BlockInteraction.h"
#include "../World/BlockUpdateSubscription.h"
#include "../World/FlatWorld.h"
#include "../World/World.h"
#include "../Protocol/ChunkDataSerializer.h"
#include "../Protocol/CreativeInventoryDecoder.h"
#include "../Protocol/PacketDecoding.h"
#include "../Protocol/PacketReader.h"
#include "../Protocol/PacketWriter.h"
#include "../Protocol/PlayPacketEncoder.h"
#include "../Protocol/PlayerActionDecoder.h"
#include "../Protocol/PlayerEntityEncoder.h"
#include "../Protocol/PlayerMovementDecoder.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <iostream>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using PacketDecoding::ReadVarInt;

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

}  // namespace

class PlaySession::BlockUpdateSignal final : public BlockUpdateSubscription::Wakeup {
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

PlaySession::PlaySession(int a_Socket, World& a_World, PlayerRegistry& a_Players, PlayerProfile a_Profile)
    : m_Socket(a_Socket), m_World(a_World), m_Players(a_Players), m_Username(a_Profile.Username) {
    m_EntityId = m_Players.Register(std::move(a_Profile));
}

PlaySession::~PlaySession() {
    if (m_EntityId) { m_Players.Remove(*m_EntityId); }
}

bool PlaySession::CheckPlayReadDeadlines(Clock::time_point a_Now, Clock::time_point a_PacketDeadline) const {
    if (a_Now >= a_PacketDeadline) { return false; }
    if (a_Now >= m_View.AcknowledgmentDeadline()) {
        std::cerr << "Chunk batch acknowledgment timed out for " << m_Username << '\n';
        return false;
    }
    return true;
}

// 检测心跳并向客户端发送区块
PlaySession::PlayTaskResult PlaySession::RunDuePlayTask(Clock::time_point a_Now, KeepAliveState& a_KeepAlive) {
    if (a_Now >= a_KeepAlive.Deadline) {
        if (a_KeepAlive.PendingId) { return PlayTaskResult::Failed; }
        // 尚未发送过包时候PendingId == std::nullopt, Deadline == max()

        const auto Id = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(a_Now.time_since_epoch()).count());

        if (!PacketWriter::Send(m_Socket, Protocol774::BuildKeepAlivePayload(Id))) { return PlayTaskResult::Failed; }
        a_KeepAlive.PendingId = Id;
        a_KeepAlive.Deadline  = Clock::now() + KeepAliveResponseTimeout;
        return PlayTaskResult::Sent;
    }

    if (a_Now >= m_View.NextBatchTime()) { return SendChunkBatch(a_Now) ? PlayTaskResult::Sent : PlayTaskResult::Failed; }
    return PlayTaskResult::Idle;  // Do nothing
}

Clock::time_point PlaySession::NextPlayWakeTime(Clock::time_point a_PacketDeadline, const KeepAliveState& a_KeepAlive) const {
    const auto PlayerSync = IsPlayerReady() ? m_NextPlayerSync : Clock::time_point::max();
    return std::min({a_PacketDeadline, a_KeepAlive.Deadline, m_View.NextBatchTime(), m_View.AcknowledgmentDeadline(), PlayerSync});
}

void PlaySession::Run() {
    if (m_EntityId == std::nullopt) { return; }

    m_BlockUpdateSignal = std::make_shared<BlockUpdateSignal>();
    if (m_BlockUpdateSignal->Fd() < 0) {
        std::cerr << "Could not create block update wake descriptor: " << std::strerror(errno) << '\n';
        return;
    }
    m_BlockUpdates = std::make_unique<BlockUpdateSubscription>(m_World, m_BlockUpdateSignal);
    if (!SendPlayInitialization() || !UpdateChunkView(FlatWorld::SpawnChunk)) { return; }
    RunPlayLoop();
}

bool PlaySession::SendPlayInitialization() {
    // 水平坐标加半格，让玩家出现在出生方块的中心。
    m_Pose              = {FlatWorld::SpawnX + 0.5, FlatWorld::SpawnY, FlatWorld::SpawnZ + 0.5};
    m_PendingTeleportId = InitialTeleportId;

    return PacketWriter::Send(m_Socket, Protocol774::BuildPlayLoginPayload(*m_EntityId, static_cast<std::uint32_t>(ChunkView::ViewDistance))) &&
           PacketWriter::Send(m_Socket, Protocol774::BuildCreativeAbilitiesPayload()) &&
           PacketWriter::Send(m_Socket, Protocol774::BuildPlayerPositionPayload(*m_PendingTeleportId, m_Pose.X, m_Pose.Y, m_Pose.Z)) &&
           PacketWriter::Send(m_Socket, Protocol774::BuildSpawnPositionPayload(FlatWorld::SpawnX, FlatWorld::SpawnY, FlatWorld::SpawnZ)) &&
           PacketWriter::Send(m_Socket, Protocol774::BuildStartWaitingForLevelChunksPayload());
}

bool PlaySession::UpdateChunkView(ChunkCoordinates a_Center) {
    if (!PacketWriter::Send(m_Socket, Protocol774::BuildViewPositionPayload(a_Center.X, a_Center.Z))) { return false; }

    const auto UnloadedChunks = m_View.MoveCenter(a_Center);
    m_BlockUpdates->ForgetChunks(UnloadedChunks);
    if (!UnloadedChunks.empty()) { m_SeenPlayerRevision.reset(); }  // 当视区移动导致区块被卸载时，强制下一轮重新计算“当前客户端应该看到哪些玩家”。
    for (const auto& Chunk : UnloadedChunks) {
        if (!PacketWriter::Send(m_Socket, Protocol774::BuildUnloadChunkPayload(Chunk.X, Chunk.Z))) { return false; }
    }
    return true;
}

bool PlaySession::SendChunkBatch(Clock::time_point a_StartedAt) {
    const auto Chunks = m_View.DueBatch(a_StartedAt);
    if (Chunks.empty()) { return true; }
    if (!PacketWriter::Send(m_Socket, Protocol774::BuildChunkBatchStartPayload())) { return false; }

    for (const auto& Coordinates : Chunks) {
        const auto Chunk = m_World.GetChunkSnapshot(Coordinates, m_BlockUpdates.get());
        if (!PacketWriter::Send(m_Socket, Protocol774::SerializeChunk(Chunk))) { return false; }
    }
    if (!PacketWriter::Send(m_Socket, Protocol774::BuildChunkBatchFinishedPayload(static_cast<std::uint32_t>(Chunks.size())))) { return false; }

    m_View.MarkBatchSent(Chunks, a_StartedAt, Clock::now());
    m_SeenPlayerRevision.reset();
    return true;
}

bool PlaySession::HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload) {
    std::size_t   Offset     = 0;
    std::uint32_t TeleportId = 0;
    if (!ReadVarInt(a_Payload, Offset, TeleportId) || (Offset != a_Payload.size()) || (m_PendingTeleportId != TeleportId)) { return false; }

    // 确认当前待处理的传送后，才开始接受移动更新。
    // 确认后置空等待新的传送
    m_PendingTeleportId.reset();
    PublishPlayerState();
    return true;
}

bool PlaySession::HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive) {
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

bool PlaySession::HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload) {
    std::size_t Offset               = 0;
    float       DesiredChunksPerTick = 0.0f;
    if (!PacketDecoding::ReadFloat32(a_Payload, Offset, DesiredChunksPerTick) || (Offset != a_Payload.size()) ||
        !std::isfinite(DesiredChunksPerTick) || (DesiredChunksPerTick <= 0.0f)) {
        return false;
    }

    m_View.AcknowledgeBatch(DesiredChunksPerTick);
    return true;
}

bool PlaySession::HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload) {
    const auto Pose = Protocol774::DecodePlayerMovement(a_PacketId, a_Payload, m_Pose);
    if (Pose == std::nullopt) { return false; }
    if (m_PendingTeleportId) { return true; }

    m_Pose = *Pose;
    PublishPlayerState();

    const auto Center = ChunkFromPosition(Pose->X, Pose->Z);
    return (m_View.Center() == Center) || UpdateChunkView(Center);
}

bool PlaySession::HandlePlayerAction(std::span<const std::uint8_t> a_Payload) {
    using Protocol774::PlayerActionType;

    const auto Action = Protocol774::DecodePlayerAction(a_Payload);
    if (Action == std::nullopt) { return false; }
    if (Action->Type > PlayerActionType::StopDestroyBlock) { return true; }  //! 暂时不处理破坏方块以外的工作

    const auto Position = Action->Position;
    if ((Action->Type == PlayerActionType::StartDestroyBlock) && !m_PendingTeleportId && HasSentBlockChunk(Position)) {
        (void)BlockInteraction::TryBreakBlockInCreative(m_World, m_Pose, Position, m_BlockUpdates.get());
    }

    return SendCurrentBlockState(Position) && PacketWriter::Send(m_Socket, Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

bool PlaySession::HandlePickItemFromBlock(std::span<const std::uint8_t> a_Payload) {
    const auto Position = Protocol774::DecodePickItemFromBlock(a_Payload);
    if (Position == std::nullopt) { return false; }
    if (m_PendingTeleportId || !HasSentBlockChunk(*Position)) { return true; }
    const auto Item = BlockInteraction::PickBlockInCreative(m_World, m_Pose, *Position);
    if (Item.Block == BlockType::Air) { return true; }

    const auto Slot = m_Hotbar.SlotForPick(Item);
    if (m_Hotbar.Items[Slot] != Item) {  // 选中槽位为空
        if (!PacketWriter::Send(m_Socket, Protocol774::BuildInventorySlotPayload(Slot, Item.Block))) { return false; }
        m_Hotbar.Items[Slot] = Item;
    }
    if (!PacketWriter::Send(m_Socket, Protocol774::BuildSelectedSlotPayload(Slot))) { return false; }  // 切换到选中槽位
    m_Hotbar.SelectedSlot = Slot;
    PublishPlayerState();
    return true;
}

bool PlaySession::HandleSetCarriedItem(std::span<const std::uint8_t> a_Payload) {
    const auto Slot = Protocol774::DecodeCarriedSlot(a_Payload);
    if (Slot == std::nullopt) { return false; }
    const auto Previous   = m_Hotbar.MainHand();
    m_Hotbar.SelectedSlot = *Slot;
    if (Previous != m_Hotbar.MainHand()) { PublishPlayerState(); }
    return true;
}

bool PlaySession::HandleSetCreativeSlot(std::span<const std::uint8_t> a_Payload) {
    const auto Update = Protocol774::DecodeCreativeSlot(a_Payload);
    if (Update == std::nullopt) { return false; }
    if (!Update->HotbarIndex) { return true; }
    const auto Previous                  = m_Hotbar.MainHand();
    m_Hotbar.Items[*Update->HotbarIndex] = Update->Item;
    if (Previous != m_Hotbar.MainHand()) { PublishPlayerState(); }
    return true;
}

bool PlaySession::HandleUseItemOn(std::span<const std::uint8_t> a_Payload) {
    const auto Action = Protocol774::DecodeUseItemOn(a_Payload);
    if (Action == std::nullopt) { return false; }

    const auto Clicked = Action->ClickedBlock;
    const auto Target  = BlockInteraction::PlacementTarget(Clicked, Action->Face);

    //! 这次仅处理左手放置方块的情况，右手放置方块和世界边界碰撞的情况暂时不处理
    if (!m_PendingTeleportId && !Action->OffHand && !Action->WorldBorderHit && HasSentBlockChunk(Clicked) && HasSentBlockChunk(Target)) {
        const auto Item = m_Hotbar.MainHand();
        (void)BlockInteraction::TryPlaceBlockInCreative(m_World, m_Pose, Clicked, Target, Item, m_BlockUpdates.get());
    }

    // 先发送点击位置和落点的权威状态，再确认序号，让客户端结束方块预测。
    return SendCurrentBlockState(Clicked) && SendCurrentBlockState(Target) &&
           PacketWriter::Send(m_Socket, Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

bool PlaySession::HasSentBlockChunk(BlockPosition a_Position) const {
    return m_View.HasSentChunk({SplitBlockCoordinate(a_Position.X).Chunk, SplitBlockCoordinate(a_Position.Z).Chunk});
}

bool PlaySession::SendCurrentBlockState(BlockPosition a_Position) {
    // 如果目标方块所在的区块还没有发送给客户端，就跳过它的方块状态同步，并把这次操作视为成功。
    if (!HasSentBlockChunk(a_Position)) { return true; }

    const auto State = m_World.GetBlock(a_Position.X, a_Position.Y, a_Position.Z);
    return State == std::nullopt || PacketWriter::Send(m_Socket, Protocol774::BuildBlockUpdatePayload(a_Position, *State));
}

bool PlaySession::SendPendingBlockUpdates() {
    std::vector<BlockUpdateSubscription::Update> Updates;  // 待发送的区块位置和方块坐标
    if (!m_BlockUpdates->TakePending(Updates)) { return false; }

    for (const auto& Update : Updates) {
        if (!m_View.HasSentChunk(Update.Chunk)) { continue; }

        // 发送世界当前的值，避免延迟处理的通知覆盖后续操作已回复的状态。

        const auto Position = Update.Position;  // 方块坐标
        const auto State    = m_World.GetBlock(Position.X, Position.Y, Position.Z);
        if (State && !PacketWriter::Send(m_Socket, Protocol774::BuildBlockUpdatePayload(Position, *State))) { return false; }
    }
    return true;
}

bool PlaySession::IsPlayerReady() const {
    return m_PlayerLoaded && !m_PendingTeleportId;
}

void PlaySession::PublishPlayerState() {
    if (IsPlayerReady()) { m_Players.PublishState(*m_EntityId, m_Pose, m_Hotbar.MainHand()); }
}

bool PlaySession::SyncVisiblePlayers() {
    auto Snapshot = m_Players.SnapshotIfChanged(m_SeenPlayerRevision, *m_EntityId);
    if (Snapshot == std::nullopt) { return true; }  // m_SeenPlayerRevision 未改变，说明没有新的玩家加入或离开视区，直接返回成功。
    m_SeenPlayerRevision = Snapshot->Revision;

    auto& Players = Snapshot->Players;

    // 移除不在客户端视区的玩家
    std::erase_if(Players, [this](const auto& a_Player) {
        const auto& Pose = a_Player.second.Pose;
        return !m_View.HasSentChunk(ChunkFromPosition(Pose.X, Pose.Z));
    });

    // 先移除消失的实体，允许同一个 UUID 断线重连后使用新的实体 ID
    for (const auto& [EntityId, Player] : m_VisiblePlayers) {
        if (Players.contains(EntityId)) { continue; }
        if (!PacketWriter::Send(m_Socket, Protocol774::BuildRemovePlayerEntityPayload(EntityId)) ||
            !PacketWriter::Send(m_Socket, Protocol774::BuildRemovePlayerInfoPayload(Player.Profile.Uuid))) {
            return false;
        }
    }

    // 添加新出现的实体，或更新已存在实体的姿态
    for (const auto& [EntityId, Player] : Players) {
        const auto Previous     = m_VisiblePlayers.find(EntityId);
        const bool NewlyVisible = Previous == m_VisiblePlayers.end();
        if (NewlyVisible) {
            // 客户端必须先收到与实体 UUID 对应的玩家资料。
            if (!PacketWriter::Send(m_Socket, Protocol774::BuildPlayerInfoPayload(Player.Profile)) ||
                !PacketWriter::Send(m_Socket, Protocol774::BuildSpawnPlayerPayload(EntityId, Player))) {
                return false;
            }
        } else if (Previous->second.Pose != Player.Pose) {
            if (!PacketWriter::Send(m_Socket, Protocol774::BuildPlayerMovementPayload(EntityId, Player.Pose))) { return false; }
            if ((Previous->second.Pose.Yaw != Player.Pose.Yaw) &&
                !PacketWriter::Send(m_Socket, Protocol774::BuildPlayerHeadYawPayload(EntityId, Player.Pose.Yaw))) {
                return false;
            }
        }
        if (NewlyVisible || Previous->second.MainHand != Player.MainHand) {
            // 有新玩家加载或者手持物块更新
            if (!PacketWriter::Send(m_Socket, Protocol774::BuildMainHandEquipmentPayload(EntityId, Player.MainHand))) { return false; }
        }
    }
    m_VisiblePlayers = std::move(Players);
    return true;
}

bool PlaySession::DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive) {
    switch (a_PacketId) {
        case ServerboundTeleportConfirm: return HandleTeleportConfirm(a_Payload);
        case ServerboundKeepAlive: return HandleKeepAliveResponse(a_Payload, a_KeepAlive);
        case ServerboundChunkBatchReceived: return HandleChunkBatchReceived(a_Payload);
        case Protocol774::ServerboundMovePlayerPosition:
        case Protocol774::ServerboundMovePlayerPositionLook:
        case Protocol774::ServerboundMovePlayerLook:
        case Protocol774::ServerboundMovePlayerStatusOnly: return HandlePlayerMovement(a_PacketId, a_Payload);
        case Protocol774::ServerboundPlayerAction: return HandlePlayerAction(a_Payload);
        case Protocol774::ServerboundPickItemFromBlock: return HandlePickItemFromBlock(a_Payload);
        case Protocol774::ServerboundSetCarriedItem: return HandleSetCarriedItem(a_Payload);
        case Protocol774::ServerboundSetCreativeSlot: return HandleSetCreativeSlot(a_Payload);
        case Protocol774::ServerboundUseItemOn: return HandleUseItemOn(a_Payload);
        case ServerboundPlayerLoaded:
            if (!a_Payload.empty()) { return false; }
            m_PlayerLoaded = true;
            PublishPlayerState();
            return true;
        default: return true;
    }
}

void PlaySession::RunPlayLoop() {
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
