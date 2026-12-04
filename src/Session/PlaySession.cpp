#include "PlaySession.h"

#include "../Game/BlockInteraction.h"
#include "../Protocol/ChunkDataSerializer.h"
#include "../Protocol/CreativeInventoryDecoder.h"
#include "../Protocol/PacketDecoding.h"
#include "../Protocol/PacketReader.h"
#include "../Protocol/PlayPacketEncoder.h"
#include "../Protocol/PlayerActionDecoder.h"
#include "../Protocol/PlayerMovementDecoder.h"
#include "../World/BlockUpdateSubscription.h"
#include "../World/FlatWorld.h"
#include "../World/World.h"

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

using Clock                                    = std::chrono::steady_clock;
constexpr auto        KeepAliveInterval        = std::chrono::seconds(15);
constexpr auto        KeepAliveResponseTimeout = std::chrono::seconds(30);
constexpr auto        PlayPacketReadTimeout    = std::chrono::seconds(5);
constexpr auto        PlayerSyncInterval       = std::chrono::milliseconds(50);
constexpr std::size_t ChunksPerLoop            = 8;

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

bool PlaySession::QueueDuePlayPackets(Clock::time_point a_Now, KeepAliveState& a_KeepAlive) {
    if (a_Now >= a_KeepAlive.Deadline) {
        if (a_KeepAlive.PendingId) { return false; }

        const auto Id = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(a_Now.time_since_epoch()).count());
        if (!m_Outbox.Enqueue(Protocol774::BuildKeepAlivePayload(Id), [&a_KeepAlive, Id] {
                a_KeepAlive.PendingId = Id;
                a_KeepAlive.Deadline  = Clock::now() + KeepAliveResponseTimeout;
            })) {
            return false;
        }
        // 已入队但尚未写出；此时只受出站写入期限约束。
        a_KeepAlive.Deadline = Clock::time_point::max();
    }

    if (!m_ChunkBatch && m_Outbox.Empty() && a_Now >= m_View.NextBatchTime()) { return BeginChunkBatch(a_Now); }
    return true;
}

Clock::time_point PlaySession::NextPlayWakeTime(Clock::time_point a_PacketDeadline, const KeepAliveState& a_KeepAlive) const {
    const auto PlayerSync = IsPlayerReady() ? m_NextPlayerSync : Clock::time_point::max();
    const auto NextBatch  = !m_ChunkBatch && m_Outbox.Empty() ? m_View.NextBatchTime() : Clock::time_point::max();
    return std::min({a_PacketDeadline, a_KeepAlive.Deadline, NextBatch, m_View.AcknowledgmentDeadline(), PlayerSync, m_Outbox.Deadline(),
                     m_ChunkOutbox.Deadline()});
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

    return m_Outbox.Enqueue(Protocol774::BuildPlayLoginPayload(*m_EntityId, static_cast<std::uint32_t>(ChunkView::ViewDistance))) &&
           m_Outbox.Enqueue(Protocol774::BuildCreativeAbilitiesPayload()) &&
           m_Outbox.Enqueue(Protocol774::BuildPlayerPositionPayload(*m_PendingTeleportId, m_Pose.X, m_Pose.Y, m_Pose.Z)) &&
           m_Outbox.Enqueue(Protocol774::BuildSpawnPositionPayload(FlatWorld::SpawnX, FlatWorld::SpawnY, FlatWorld::SpawnZ)) &&
           m_Outbox.Enqueue(Protocol774::BuildStartWaitingForLevelChunksPayload());
}

bool PlaySession::UpdateChunkView(ChunkCoordinates a_Center) {
    if (!m_Outbox.Enqueue(Protocol774::BuildViewPositionPayload(a_Center.X, a_Center.Z))) { return false; }

    const auto UnloadedChunks = m_View.MoveCenter(a_Center);
    m_BlockUpdates->ForgetChunks(UnloadedChunks);

    // 当视区移动导致区块被卸载时，强制下一轮重新计算“当前客户端应该看到哪些玩家”
    if (!UnloadedChunks.empty()) { m_PlayerReplication.InvalidateVisibility(); }
    for (const auto& Chunk : UnloadedChunks) {
        if (!m_Outbox.Enqueue(Protocol774::BuildUnloadChunkPayload(Chunk.X, Chunk.Z))) { return false; }
    }
    return true;
}

// 构造一批新的可发送区块队列
bool PlaySession::BeginChunkBatch(Clock::time_point a_StartedAt) {
    const auto Chunks = m_View.DueBatch(a_StartedAt);
    if (Chunks.empty()) { return true; }
    if (!m_ChunkOutbox.Enqueue(Protocol774::BuildChunkBatchStartPayload())) { return false; }

    m_ChunkBatch.emplace();
    m_ChunkBatch->Chunks.assign(Chunks.begin(), Chunks.end());
    m_View.BeginBatch(Chunks, a_StartedAt);
    return true;
}

// 把当前区块批次的下一小段准备好，放进区块发送队列
bool PlaySession::QueueChunkBatchSlice() {
    auto&      Batch = *m_ChunkBatch;
    const auto End   = std::min(Batch.NextToQueue + ChunksPerLoop, Batch.Chunks.size());
    while (Batch.NextToQueue < End) {
        const auto Coordinates = Batch.Chunks[Batch.NextToQueue];
        const auto Chunk       = m_World.GetChunkSnapshot(Coordinates, m_View.HasSentChunk(Coordinates) ? m_BlockUpdates.get() : nullptr);

        if (!m_ChunkOutbox.Enqueue(Protocol774::SerializeChunk(Chunk), [this] { ++m_ChunkBatch->Written; })) { return false; }
        ++Batch.NextToQueue;
    }
    if (Batch.NextToQueue < Batch.Chunks.size()) { return true; }  // 批次未填满

    return m_ChunkOutbox.Enqueue(Protocol774::BuildChunkBatchFinishedPayload(static_cast<std::uint32_t>(Batch.Chunks.size())), [this] {
        m_View.FinishBatch(Clock::now());
        m_ChunkBatch.reset();
        m_PlayerReplication.InvalidateVisibility();
    });
}

// 决定 Play 循环这一轮要往 socket 发送哪个队列：普通包，还是当前区块批次。
bool PlaySession::FlushPlayOutput() {
    if (Clock::now() >= m_Outbox.Deadline()) { return false; }
    if (m_ChunkBatch == std::nullopt) { return m_Outbox.Flush(m_Socket); }  // 没有待发送区块时更新普通包(玩家位置等)
    if (m_ChunkOutbox.Empty() && !QueueChunkBatchSlice()) { return false; }
    return m_ChunkOutbox.Flush(m_Socket);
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

    return SendCurrentBlockState(Position) && m_Outbox.Enqueue(Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

bool PlaySession::HandlePickItemFromBlock(std::span<const std::uint8_t> a_Payload) {
    const auto Position = Protocol774::DecodePickItemFromBlock(a_Payload);
    if (Position == std::nullopt) { return false; }
    if (m_PendingTeleportId || !HasSentBlockChunk(*Position)) { return true; }
    const auto Item = BlockInteraction::PickBlockInCreative(m_World, m_Pose, *Position);
    if (Item.Block == BlockType::Air) { return true; }

    const auto Slot = m_Hotbar.SlotForPick(Item);
    if (m_Hotbar.Items[Slot] != Item) {  // 选中槽位为空
        if (!m_Outbox.Enqueue(Protocol774::BuildInventorySlotPayload(Slot, Item.Block))) { return false; }
        m_Hotbar.Items[Slot] = Item;
    }
    if (!m_Outbox.Enqueue(Protocol774::BuildSelectedSlotPayload(Slot))) { return false; }  // 切换到选中槽位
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
           m_Outbox.Enqueue(Protocol774::BuildBlockChangedAckPayload(Action->Sequence));
}

bool PlaySession::HasSentBlockChunk(BlockPosition a_Position) const {
    const ChunkCoordinates Chunk{SplitBlockCoordinate(a_Position.X).Chunk, SplitBlockCoordinate(a_Position.Z).Chunk};
    if (!m_View.HasSentChunk(Chunk)) { return false; }
    if (!m_ChunkBatch) { return true; }

    const auto Unwritten = std::span(m_ChunkBatch->Chunks).subspan(m_ChunkBatch->Written);
    return std::ranges::find(Unwritten, Chunk) == Unwritten.end();
}

bool PlaySession::SendCurrentBlockState(BlockPosition a_Position) {
    // 如果目标方块所在的区块还没有发送给客户端，就跳过它的方块状态同步，并把这次操作视为成功。
    if (!HasSentBlockChunk(a_Position)) { return true; }

    const auto State = m_World.GetBlock(a_Position.X, a_Position.Y, a_Position.Z);
    return State == std::nullopt || m_Outbox.Enqueue(Protocol774::BuildBlockUpdatePayload(a_Position, *State));
}

bool PlaySession::SendPendingBlockUpdates() {
    std::vector<BlockUpdateSubscription::Update> Updates;  // 待发送的区块位置和方块坐标
    if (!m_BlockUpdates->TakePending(Updates)) { return false; }

    for (const auto& Update : Updates) {
        if (!m_View.HasSentChunk(Update.Chunk)) { continue; }

        // 发送世界当前的值，避免延迟处理的通知覆盖后续操作已回复的状态。

        const auto Position = Update.Position;  // 方块坐标
        const auto State    = m_World.GetBlock(Position.X, Position.Y, Position.Z);
        if (State && !m_Outbox.Enqueue(Protocol774::BuildBlockUpdatePayload(Position, *State))) { return false; }
    }
    return true;
}

bool PlaySession::IsPlayerReady() const {
    return m_PlayerLoaded && !m_PendingTeleportId;
}

void PlaySession::PublishPlayerState() {
    if (IsPlayerReady()) { m_Players.PublishState(*m_EntityId, m_Pose, m_Hotbar.MainHand()); }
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

        if (!FlushPlayOutput() || !QueueDuePlayPackets(Clock::now(), KeepAlive)) { return; }

        if (!SendPendingBlockUpdates()) { return; }
        if (IsPlayerReady() && Clock::now() >= m_NextPlayerSync) {
            m_NextPlayerSync = Clock::now() + PlayerSyncInterval;
            if (!m_PlayerReplication.Sync(m_Outbox, m_Players, *m_EntityId, m_View)) { return; }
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

        if (m_ChunkBatch && m_ChunkOutbox.Empty()) { continue; }

        const auto WakeTime = NextPlayWakeTime(PacketDeadline, KeepAlive);
        const auto Now      = Clock::now();
        if (WakeTime <= Now) { continue; }
        const auto Timeout =
            WakeTime == Clock::time_point::max() ? -1 : static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(WakeTime - Now).count());

        const bool HasOutput    = m_ChunkBatch ? !m_ChunkOutbox.Empty() : !m_Outbox.Empty();
        const auto SocketEvents = static_cast<short>(POLLIN | (HasOutput ? POLLOUT : 0));
        pollfd     Events[]{{m_Socket, SocketEvents, 0}, {m_BlockUpdateSignal->Fd(), POLLIN, 0}};
        const auto PollResult = poll(Events, 2, Timeout);
        if ((PollResult < 0) && (errno != EINTR)) { return; }
        if ((PollResult > 0) && (((Events[0].revents | Events[1].revents) & (POLLERR | POLLNVAL)) != 0)) { return; }
        if (PollResult > 0 && (Events[1].revents & POLLIN) && !m_BlockUpdateSignal->Consume()) { return; }
    }
}
