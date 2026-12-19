#include "PlaySession.h"

#include "../Game/BlockInteraction.h"
#include "../Protocol/CreativeInventoryDecoder.h"
#include "../Protocol/PacketDecoding.h"
#include "../Protocol/PacketReader.h"
#include "../Protocol/PacketWriter.h"
#include "../Protocol/PlayPacketEncoder.h"
#include "../Protocol/PlayerActionDecoder.h"
#include "../Protocol/PlayerMovementDecoder.h"
#include "../World/BlockUpdateSubscription.h"
#include "../World/FlatWorld.h"
#include "../World/World.h"
#include "SessionPackets.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>
#include <syncstream>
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

using Clock                                 = std::chrono::steady_clock;
constexpr auto        KeepAliveInterval     = std::chrono::seconds(15);
constexpr auto        PlayIdleTimeout       = std::chrono::seconds(30);
constexpr auto        PlayPacketReadTimeout = std::chrono::seconds(5);
constexpr auto        PlayerSyncInterval    = std::chrono::milliseconds(50);
constexpr std::size_t MaxDeferredPackets    = 128;
constexpr std::size_t MaxDeferredBytes      = 2 * 1024 * 1024;
constexpr std::size_t ChunksPerLoop         = 8;
constexpr std::size_t MaxPrefetch           = 16;
constexpr auto        QueueRetryDelay       = std::chrono::milliseconds(10);
constexpr std::size_t BatchByteTarget       = 1024 * 1024;  // 达到目标后结束本批，最多多准备一个区块，给 2 MiB 出站队列留出余量。

// 从选定批次开始计时，不能因切片、重试或区块就绪而重置。0 只关闭时间限制。
Clock::time_point BatchPrepareDeadline(Clock::time_point a_StartedAt) {
    static const auto Budget = [] {
        constexpr auto Default = std::chrono::milliseconds(75);
        const auto*    Value   = std::getenv("MYSERVER_CHUNK_BATCH_MS");
        if (!Value) { return Default; }
        const auto*   End       = Value + std::strlen(Value);
        std::uint32_t Millis    = 0;
        const auto [Ptr, Error] = std::from_chars(Value, End, Millis);
        if (Error != std::errc{} || Ptr != End) {
            std::cerr << "Invalid MYSERVER_CHUNK_BATCH_MS, using " << Default.count() << " ms\n";
            return Default;
        }
        return std::chrono::milliseconds(Millis);
    }();
    return Budget.count() == 0 ? Clock::time_point::max() : a_StartedAt + Budget;
}

bool LogChunkBatches() {
    static const bool Enabled = [] {
        const auto* Value = std::getenv("MYSERVER_CHUNK_STATS");
        return Value && std::string_view(Value) == "1";
    }();
    return Enabled;
}

}  // namespace

class PlaySession::PlayWakeup final : public BlockUpdateSubscription::Wakeup {
   public:
    PlayWakeup() = default;
    ~PlayWakeup() override {
        if (m_Fd >= 0) { close(m_Fd); }
    }
    PlayWakeup(const PlayWakeup&)            = delete;
    PlayWakeup& operator=(const PlayWakeup&) = delete;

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

PlaySession::PlaySession(int             a_Socket,
                         World&          a_World,
                         PlayerRegistry& a_Players,
                         GameLoop&       a_Game,
                         PlayerProfile   a_Profile,
                         SessionPackets& a_Packets)
    : m_Socket(a_Socket),
      m_World(a_World),
      m_Players(a_Players),
      m_Game(a_Game),
      m_Packets(a_Packets),
      m_Username(a_Profile.Username),
      m_Outbox(a_Packets.Framing),
      m_ChunkOutbox(a_Packets.Framing) {
    if (const auto Joined = m_Game.Join(a_Profile)) {
        m_EntityId      = Joined->EntityId;
        m_Pose          = Joined->Pose;
        m_InitialHotbar = Joined->Hotbar;
    } else {
        const auto Reason =
            m_Players.IsRegistered(a_Profile) ? "A player with this identity is already logged in." : "The server could not admit this player.";
        (void)PacketWriter::Send(m_Socket, Protocol774::BuildPlayDisconnectPayload(Reason), m_Packets.Framing);
    }
}

PlaySession::~PlaySession() {
    if (m_EntityId != std::nullopt) { m_Game.Leave(*m_EntityId); }
}

bool PlaySession::CheckPlayReadDeadlines(Clock::time_point a_Now, Clock::time_point a_PacketDeadline) const {
    if (a_Now >= a_PacketDeadline) { return false; }
    if (a_Now >= m_View.AcknowledgmentDeadline()) {
        std::cerr << "Chunk batch acknowledgment timed out for " << m_Username << '\n';
        return false;
    }
    return true;
}

// 定时发包，每轮检测心跳和下一批次区块是否可以发送，如果条件满足就在 `m_ChunkBatch` 构造一批新的可发送区块队列
bool PlaySession::QueueDuePlayPackets(Clock::time_point a_Now, KeepAliveState& a_KeepAlive) {
    // 心跳超时不断连，仅测量延迟
    if (a_Now >= a_KeepAlive.NextSend) {
        const auto Id = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(a_Now.time_since_epoch()).count());
        if (!m_Outbox.Enqueue(Protocol774::BuildKeepAlivePayload(Id), [&a_KeepAlive, Id] {
                a_KeepAlive.PendingId = Id;
                a_KeepAlive.SentAt    = Clock::now();
                a_KeepAlive.NextSend  = a_KeepAlive.SentAt + KeepAliveInterval;
            })) {
            return false;
        }
        // 已入队但尚未写出；此时只受出站写入期限约束。
        a_KeepAlive.NextSend = Clock::time_point::max();
    }

    // 满足条件时往 `m_ChunkBatch` 压入待发送区块的坐标
    if (!m_ChangingView && m_ChunkBatch == std::nullopt && m_Outbox.Empty() && a_Now >= m_View.NextBatchTime()) {
        const auto Chunks = m_View.DueBatch(a_Now);
        if (Chunks.empty()) { return true; }
        m_ChunkBatch.emplace();
        m_ChunkBatch->StartedAt       = a_Now;
        m_ChunkBatch->PrepareDeadline = BatchPrepareDeadline(a_Now);
        m_ChunkBatch->Chunks.assign(Chunks.begin(), Chunks.end());
    }
    return true;
}

Clock::time_point PlaySession::NextPlayWakeTime(Clock::time_point a_PacketDeadline, const KeepAliveState& a_KeepAlive) const {
    const auto PlayerSync = IsPlayerReady() ? m_NextPlayerSync : Clock::time_point::max();
    const auto NextBatch  = !m_ChangingView && !m_ChunkBatch && m_Outbox.Empty() ? m_View.NextBatchTime() : Clock::time_point::max();
    auto       NextStep   = Clock::time_point::max();
    if (!m_ChangingView && m_ChunkBatch && m_ChunkOutbox.Empty() && m_Outbox.Empty()) {
        NextStep = m_ChunkBatch->NextStep;
        // 已有帧才设置超时唤醒；首块尚未就绪时仍等 eventfd，避免在过期时间点空转。
        if (!m_ChunkBatch->Frames.empty()) { NextStep = std::min(NextStep, m_ChunkBatch->PrepareDeadline); }
    }
    return std::min({a_PacketDeadline, a_KeepAlive.NextSend, NextBatch, NextStep, m_View.AcknowledgmentDeadline(), PlayerSync, m_Outbox.Deadline(),
                     m_ChunkOutbox.Deadline()});
}

void PlaySession::Run() {
    if (m_EntityId == std::nullopt) { return; }

    m_Wakeup = std::make_shared<PlayWakeup>();
    if (m_Wakeup->Fd() < 0) {
        std::cerr << "Could not create Play wake descriptor: " << std::strerror(errno) << '\n';
        return;
    }
    m_BlockUpdates = std::make_shared<BlockUpdateSubscription>(m_World, m_Wakeup);
    if (!SendPlayInitialization()) { return; }
    RunPlayLoop();
}

bool PlaySession::SendPlayInitialization() {
    m_PendingTeleportId = InitialTeleportId;

    if (!m_Outbox.Enqueue(Protocol774::BuildPlayLoginPayload(*m_EntityId, static_cast<std::uint32_t>(ChunkView::ViewDistance))) ||
        !m_Outbox.Enqueue(Protocol774::BuildCreativeAbilitiesPayload()) ||
        !m_Outbox.Enqueue(Protocol774::BuildPlayerPositionPayload(*m_PendingTeleportId, m_Pose)) ||
        !m_Outbox.Enqueue(Protocol774::BuildSpawnPositionPayload(FlatWorld::SpawnX, FlatWorld::SpawnY, FlatWorld::SpawnZ)) ||
        !m_Outbox.Enqueue(Protocol774::BuildStartWaitingForLevelChunksPayload()) || !UpdateChunkView(ChunkFromPosition(m_Pose.X, m_Pose.Z))) {
        return false;
    }

    // 新进入世界的客户端默认快捷栏为空、选中第 0 格。
    for (std::size_t Slot = 0; Slot < m_InitialHotbar.Items.size(); ++Slot) {
        const auto& Item = m_InitialHotbar.Items[Slot];
        if (Item.Block != BlockType::Air && !m_Outbox.Enqueue(Protocol774::BuildInventorySlotPayload(Slot, Item))) { return false; }
    }
    return m_InitialHotbar.SelectedSlot == 0 || m_Outbox.Enqueue(Protocol774::BuildSelectedSlotPayload(m_InitialHotbar.SelectedSlot));
}

bool PlaySession::UpdateChunkView(ChunkCoordinates a_Center) {
    // 位置更新后我们选择取消旧的准备批次，按照新的视区重新调度。
    CancelPreparingBatch();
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

// 未开始发送的旧批次直接取消；已开始写入的批次必须完整发完。
void PlaySession::CancelPreparingBatch() {
    //*注意 m_ChunkOutbox 是一整批一整批发送的，m_ChunkOutbox 非空自然就表示 m_ChunkBatch 还有待发送的区块
    if (m_ChunkBatch == std::nullopt || !m_ChunkOutbox.Empty()) { return; }
    const auto& Batch = *m_ChunkBatch;
    if (!Batch.Frames.empty()) { m_BlockUpdates->ForgetChunks(std::span(Batch.Chunks).first(Batch.Frames.size())); }
    m_ChunkBatch.reset();
}

/**
 * @brief 非阻塞地推进当前批次的异步区块加载进度
 *
 * 使用有界滑动窗口预取区块，最多同时保留 MaxPrefetch 个尚未领取结果的加载请求，并按区块发送顺序检查加载结果。
 *
 * 线程池拒绝任务时延迟重试；队首任务尚未完成时，返回事件循环，等待工作线程通过 eventfd 唤醒连接。
 *
 * @return 队首已就绪并成功领取时返回 true；否则返回 false，保留已准备的前缀。
 * @note 本函数不获取区块快照、不登记方块更新订阅，也不负责区块序列化和网络发送。
 */
bool PlaySession::AdvanceChunkLoads() {
    auto& Batch = *m_ChunkBatch;
    if (Batch.RetryAt == std::nullopt || Clock::now() >= *Batch.RetryAt) {
        Batch.RetryAt.reset();

        // 提交任务时，始终按照坐标数组的顺序提交
        auto Index = Batch.Frames.size() + Batch.Loading.size();
        while (Batch.Loading.size() < MaxPrefetch && Index < Batch.Chunks.size()) {
            auto Ready = m_World.RequestChunk(Batch.Chunks[Index], m_Wakeup);
            if (!Ready.valid()) {
                Batch.RetryAt = Clock::now() + QueueRetryDelay;
                break;
            }
            Batch.Loading.push_back(std::move(Ready));
            ++Index;
        }
    }

    // 非阻塞检查队首任务是否完成
    if (Batch.Loading.empty() || Batch.Loading.front().wait_for(Clock::duration::zero()) != std::future_status::ready) {
        // 任务尚未完成，处理其它事情
        Batch.NextStep = Batch.RetryAt.value_or(Clock::time_point::max());
        return false;
    }

    Batch.Loading.front().get();
    Batch.Loading.pop_front();
    Batch.NextStep = Clock::time_point::min();
    return true;
}

// 从当前区块批次 `m_ChunkBatch` 拿出一批区块坐标，经过预处理后压入 `m_ChunkBatch.Frame`。
// 如果准备完毕，则调用 `QueuePreparedBatch()` 将区块压入待发送队列
bool PlaySession::PrepareChunkBatchSlice() {
    auto&      Batch    = *m_ChunkBatch;
    const auto SliceEnd = Batch.Frames.size() + ChunksPerLoop;
    while (Batch.Frames.size() < Batch.Chunks.size() && Batch.PreparedBytes < BatchByteTarget) {
        if (!Batch.Frames.empty() && Clock::now() >= Batch.PrepareDeadline) { break; }  // 超时就不等待慢的区块加载了，立即发送已处理区块
        if (Batch.Frames.size() == SliceEnd) { return true; }
        if (!AdvanceChunkLoads()) { return true; }

        // 流水线发送队首区块
        const auto Snapshot = m_World.TryGetChunkSnapshot(Batch.Chunks[Batch.Frames.size()], m_BlockUpdates.get());
        if (!Snapshot) {
            // 慢批次的早期区块可能已被回收，此时还未放入发送队列，可以安全重试。
            CancelPreparingBatch();
            return true;
        }
        auto Frame = m_Packets.FrameChunk(*Snapshot);
        if (Frame.empty()) { return false; }
        Batch.PreparedBytes += Frame.size();
        Batch.Frames.push_back(std::move(Frame));
    }
    return QueuePreparedBatch();
}

bool PlaySession::QueuePreparedBatch() {
    auto& Batch = *m_ChunkBatch;
    Batch.Loading.clear();
    Batch.Chunks.resize(Batch.Frames.size());
    if (!m_ChunkOutbox.Enqueue(Protocol774::BuildChunkBatchStartPayload())) { return false; }
    for (auto& Frame : Batch.Frames) {
        if (!m_ChunkOutbox.EnqueueFrame(std::move(Frame), [this] { ++m_ChunkBatch->Written; })) { return false; }
    }
    Batch.Frames.clear();
    const auto Count = static_cast<std::uint32_t>(Batch.Chunks.size());
    if (!m_ChunkOutbox.Enqueue(Protocol774::BuildChunkBatchFinishedPayload(Count), [this] {
            m_View.FinishBatch(Clock::now());
            m_ChunkBatch.reset();
            m_PlayerReplication.InvalidateVisibility();
        })) {
        return false;
    }
    m_View.BeginBatch(Batch.Chunks, Batch.StartedAt);

    // 在新的区块上发送积压的方块修改操作
    for (const auto Position : Batch.DeferredUpdates) {
        if (!QueueBlockUpdate(Position)) { return false; }
    }
    return true;
}

// 决定 Play 循环这一轮要往 socket 发送哪个队列：普通包，还是当前区块批次。
bool PlaySession::FlushPlayOutput() {
    if (Clock::now() >= m_Outbox.Deadline()) { return false; }
    if (!m_ChunkOutbox.Empty()) { return m_ChunkOutbox.Flush(m_Socket); }
    if (!m_Outbox.Flush(m_Socket)) { return false; }  // 不能在普通包写到一半时插入区块批次，批次开始后也不能插入普通包。
    if (!m_Outbox.Empty() || !m_ChunkBatch || m_ChangingView) { return true; }
    if (!PrepareChunkBatchSlice()) { return false; }
    return m_ChunkOutbox.Flush(m_Socket);
}

bool PlaySession::HandleTeleportConfirm(std::span<const std::uint8_t> a_Payload) {
    std::size_t   Offset     = 0;
    std::uint32_t TeleportId = 0;
    if (!ReadVarInt(a_Payload, Offset, TeleportId) || (Offset != a_Payload.size()) || (m_PendingTeleportId != TeleportId)) { return false; }

    // 确认当前待处理的传送后，才开始接受移动更新。
    // 确认后置空等待新的传送
    m_PendingTeleportId.reset();
    return !IsPlayerReady() || SubmitGameCommand(GameLoop::Ready{});
}

bool PlaySession::HandleKeepAliveResponse(std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive) {
    std::size_t   Offset      = 0;
    std::uint64_t KeepAliveId = 0;

    if (!a_KeepAlive.PendingId || !PacketDecoding::ReadBigEndian(a_Payload, Offset, KeepAliveId) || Offset != a_Payload.size() ||
        KeepAliveId != *a_KeepAlive.PendingId) {
        return true;  // 必须回复上一轮的心跳PendingId，否则会被抛弃
    }

    const auto Now       = Clock::now();
    const auto RoundTrip = std::chrono::duration_cast<std::chrono::milliseconds>(Now - a_KeepAlive.SentAt);
    std::clog << "Play latency for " << m_Username << ": " << RoundTrip.count() << " ms\n";
    a_KeepAlive.PendingId.reset();
    // 若下一次心跳已经排队，不改变它的发送状态。
    if (a_KeepAlive.NextSend != Clock::time_point::max()) { a_KeepAlive.NextSend = Now + KeepAliveInterval; }

    return true;
}

// 向客户端发送区块完成后，处理向服务端回送的期望发送速率
bool PlaySession::HandleChunkBatchReceived(std::span<const std::uint8_t> a_Payload) {
    std::size_t Offset               = 0;
    float       DesiredChunksPerTick = 0.0f;
    if (!PacketDecoding::ReadFloat32(a_Payload, Offset, DesiredChunksPerTick) || (Offset != a_Payload.size()) ||
        !std::isfinite(DesiredChunksPerTick) || (DesiredChunksPerTick <= 0.0f)) {
        return false;
    }

    const auto Feedback = m_View.AcknowledgeBatch(DesiredChunksPerTick);
    if (Feedback && LogChunkBatches()) {
        const auto Millis = [](Clock::duration Duration) { return std::chrono::duration<double, std::milli>(Duration).count(); };
        std::osyncstream(std::clog) << "Chunk batch player=" << m_Username << " chunks=" << Feedback->ChunkCount
                                    << " prepare_ms=" << Millis(Feedback->Preparation) << " write_ms=" << Millis(Feedback->Write)
                                    << " ack_ms=" << Millis(Feedback->AckWait) << " desired_chunks_per_tick=" << DesiredChunksPerTick
                                    << " applied_chunks_per_tick=" << Feedback->AppliedChunksPerTick << '\n';
    }
    return true;
}

bool PlaySession::HandlePlayerMovement(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload) {
    const auto Pose = Protocol774::DecodePlayerMovement(a_PacketId, a_Payload, m_Pose);
    if (m_PendingTeleportId != std::nullopt) { return true; }  // 等待确认
    if (Pose == std::nullopt) { return false; }                // 客户端传来的玩家状态包解析异常

    m_ChangingView = m_View.Center() != ChunkFromPosition(Pose->X, Pose->Z);
    return SubmitGameCommand(GameLoop::Move{*Pose});
}

bool PlaySession::HandlePlayerAction(std::span<const std::uint8_t> a_Payload) {
    using Protocol774::PlayerActionType;

    const auto Action = Protocol774::DecodePlayerAction(a_Payload);
    if (!Action) { return false; }
    if (Action->Type == PlayerActionType::DropItem || Action->Type == PlayerActionType::DropAllItems) {
        return !IsPlayerReady() || SubmitGameCommand(GameLoop::Drop{Action->Type == PlayerActionType::DropAllItems});
    }
    if (Action->Type > PlayerActionType::StopDestroyBlock) { return true; }  //! 其余尚未实现的 Player Action 暂时忽略。

    const bool Visible = HasSentBlockChunk(Action->Position);
    const bool Apply   = Action->Type == PlayerActionType::StartDestroyBlock && !m_PendingTeleportId && Visible;
    return SubmitGameCommand(GameLoop::BlockAction{Action->Position, std::nullopt, Apply, {Visible, false}, Action->Sequence, m_BlockUpdates});
}

bool PlaySession::HandlePickItemFromBlock(std::span<const std::uint8_t> a_Payload) {
    const auto Position = Protocol774::DecodePickItemFromBlock(a_Payload);
    if (!Position) { return false; }
    if (m_PendingTeleportId || !HasSentBlockChunk(*Position)) { return true; }
    return SubmitGameCommand(GameLoop::PickBlock{*Position});
}

bool PlaySession::HandleHotbarSlotSelection(std::span<const std::uint8_t> a_Payload) {
    const auto Slot = Protocol774::DecodeCarriedSlot(a_Payload);
    return Slot && SubmitGameCommand(GameLoop::SelectSlot{*Slot});
}

bool PlaySession::HandleSetCreativeSlot(std::span<const std::uint8_t> a_Payload) {
    const auto Update = Protocol774::DecodeCreativeSlot(a_Payload);
    return Update && (!Update->HotbarIndex || SubmitGameCommand(GameLoop::SetSlot{*Update->HotbarIndex, Update->Item}));
}

bool PlaySession::HandleBlockPlacement(std::span<const std::uint8_t> a_Payload) {
    const auto Action = Protocol774::DecodeUseItemOn(a_Payload);
    if (!Action) { return false; }

    const auto Clicked        = Action->ClickedBlock;
    const auto Target         = BlockInteraction::PlacementTarget(Clicked, Action->Face);
    const bool ClickedVisible = HasSentBlockChunk(Clicked);
    const bool TargetVisible  = HasSentBlockChunk(Target);
    const bool Apply          = !m_PendingTeleportId && !Action->OffHand && !Action->WorldBorderHit && ClickedVisible && TargetVisible;
    return SubmitGameCommand(GameLoop::BlockAction{Clicked, Target, Apply, {ClickedVisible, TargetVisible}, Action->Sequence, m_BlockUpdates});
}

bool PlaySession::HasSentBlockChunk(BlockPosition a_Position) const {
    const ChunkCoordinates Chunk{SplitBlockCoordinate(a_Position.X).Chunk, SplitBlockCoordinate(a_Position.Z).Chunk};
    if (!m_View.HasSentChunk(Chunk)) { return false; }
    if (!m_ChunkBatch) { return true; }

    const auto Unwritten = std::span(m_ChunkBatch->Chunks).subspan(m_ChunkBatch->Written);
    return std::ranges::find(Unwritten, Chunk) == Unwritten.end();
}

bool PlaySession::QueueBlockUpdate(BlockPosition a_Position) {
    // 只缓存坐标，发送时读取最新值，避免延迟通知覆盖后续操作。
    const auto State = m_World.GetBlock(a_Position.X, a_Position.Y, a_Position.Z);
    return !State || m_Outbox.Enqueue(Protocol774::BuildBlockUpdatePayload(a_Position, *State));
}

bool PlaySession::SendPendingBlockUpdates() {
    std::vector<BlockUpdateSubscription::Update> Updates;  // 待发送的区块位置和方块坐标
    if (!m_BlockUpdates->TakePending(Updates)) { return false; }

    for (const auto& Update : Updates) {
        if (m_View.HasSentChunk(Update.Chunk)) {
            // 发生在可见区块内的修改立即发送
            if (!QueueBlockUpdate(Update.Position)) { return false; }
        } else if (m_ChunkBatch != std::nullopt && !m_ChunkBatch->Frames.empty()) {
            // 方块修改的位置在已经完成封帧但还没有发送给客户端的区块上
            // 此时为了保证同步性，需要等待发送的区块加载完成才发送修改

            auto& Batch = *m_ChunkBatch;
            if (!Batch.DeferredPositions.insert(Update.Position).second) { continue; }  // 同一个位置只记录一次更新
            if (Batch.DeferredUpdates.size() == BlockUpdateSubscription::MaxPendingUpdates) { return false; }

            // 暂存修改，在发送区块 QueuePreparedBatch() 时，再一并发送修改
            Batch.DeferredUpdates.push_back(Update.Position);
        }
    }
    return true;
}

bool PlaySession::IsPlayerReady() const {
    return m_PlayerLoaded && !m_PendingTeleportId;
}

// 向 Game 线程提交待处理的任务
bool PlaySession::SubmitGameCommand(GameLoop::Command a_Command) {
    m_GameResult = m_Game.Submit(*m_EntityId, std::move(a_Command), [Signal = m_Wakeup] { Signal->Notify(); });
    return m_GameResult.valid();  // 只返回future有效性，实际取出在 CompleteGameCommand() 中
}

// 在连接线程里领取游戏线程的执行结果，并把它转换成本连接的状态更新或待发送的数据包。 它不执行游戏命令本身，也不会阻塞等结果。
bool PlaySession::CompleteGameCommand() {
    // 没有待领取的处理结果直接返回
    if (!m_GameResult.valid() || m_GameResult.wait_for(std::chrono::seconds::zero()) != std::future_status::ready) { return true; }

    GameLoop::Result Result;
    try {
        Result = m_GameResult.get();
    } catch (const std::exception& Error) {
        std::cerr << "Game command failed for " << m_Username << ": " << Error.what() << '\n';
        return false;
    }

    // 把这些Game线程处理好的数据打包给发送队列
    if (Result.Pose != std::nullopt) {
        m_ChangingView    = false;
        m_Pose            = *Result.Pose;
        const auto Center = ChunkFromPosition(m_Pose.X, m_Pose.Z);
        if (m_View.Center() != Center && !UpdateChunkView(Center)) { return false; }
    }
    for (std::size_t Slot = 0; Slot < Result.UpdatedSlots.size(); ++Slot) {
        const auto& Item = Result.UpdatedSlots[Slot];
        if (Item && !m_Outbox.Enqueue(Protocol774::BuildInventorySlotPayload(Slot, *Item))) { return false; }
    }
    if (Result.Picked != std::nullopt) {
        const auto& Pick = *Result.Picked;
        if (Pick.Changed && !m_Outbox.Enqueue(Protocol774::BuildInventorySlotPayload(Pick.Slot, Pick.Item))) { return false; }
        if (!m_Outbox.Enqueue(Protocol774::BuildSelectedSlotPayload(Pick.Slot))) { return false; }
    }
    for (const auto& State : Result.Blocks) {
        if (State != std::nullopt && !m_Outbox.Enqueue(Protocol774::BuildBlockUpdatePayload(State->Position, State->Block))) { return false; }
    }
    // 不需要发 ACK 就返回 true；需要发 ACK，就返回 ACK 是否成功入队。
    return Result.Sequence == std::nullopt || m_Outbox.Enqueue(Protocol774::BuildBlockChangedAckPayload(*Result.Sequence));
}

//
bool PlaySession::ReceivePlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload, KeepAliveState& a_KeepAlive) {
    switch (a_PacketId) {
        case ServerboundKeepAlive: return HandleKeepAliveResponse(a_Payload, a_KeepAlive);
        case ServerboundChunkBatchReceived: return HandleChunkBatchReceived(a_Payload);
        default: break;
    }
    // 没有待领取的Game结果且还没有入站包，直接处理当前结果
    if (!m_GameResult.valid() && m_DeferredPackets.empty()) { return DispatchPlayPacket(a_PacketId, a_Payload); }

    // 存包
    if (m_DeferredPackets.size() >= MaxDeferredPackets || a_Payload.size() > MaxDeferredBytes - m_DeferredBytes) { return false; }
    m_DeferredPackets.push_back({a_PacketId, {a_Payload.begin(), a_Payload.end()}});
    m_DeferredBytes += a_Payload.size();
    return true;
}

bool PlaySession::DispatchPlayPacket(std::uint32_t a_PacketId, std::span<const std::uint8_t> a_Payload) {
    // PacketId
    // ├── 0x23  中键选取方块
    // ├── 0x28  Player Action
    // │   ├── 0  开始挖掘
    // │   ├── 1  取消挖掘
    // │   ├── 2  结束挖掘
    // │   ├── 3  丢弃整组
    // │   ├── 4  丢弃一个
    // │   ├── 5  停止使用物品
    // │   ├── 6  交换主副手
    // │   └── 7  戳刺
    // └── 0x3F  对方块使用物品

    switch (a_PacketId) {
        case ServerboundTeleportConfirm: return HandleTeleportConfirm(a_Payload);
        case Protocol774::ServerboundMovePlayerPosition:
        case Protocol774::ServerboundMovePlayerPositionLook:
        case Protocol774::ServerboundMovePlayerLook:
        case Protocol774::ServerboundMovePlayerStatusOnly: return HandlePlayerMovement(a_PacketId, a_Payload);  // 仅上报着地和水平碰撞状态
        case Protocol774::ServerboundPlayerAction: return HandlePlayerAction(a_Payload);                        // 按动作类型处理挖掘、丢弃等操作
        case Protocol774::ServerboundPickItemFromBlock: return HandlePickItemFromBlock(a_Payload);              // 中键选取指向的方块
        case Protocol774::ServerboundSelectHotbarSlot: return HandleHotbarSlotSelection(a_Payload);             // 切换快捷栏选中槽位（数字键或滚轮）
        case Protocol774::ServerboundSetCreativeSlot: return HandleSetCreativeSlot(a_Payload);                  // 创造模式下修改槽位内容或清空槽位
        case Protocol774::ServerboundUseItemOn: return HandleBlockPlacement(a_Payload);                         // 对方块使用物品，目前只处理放置方块
        case ServerboundPlayerLoaded:
            if (!a_Payload.empty()) { return false; }  // 不能有载荷
            if (m_PlayerLoaded) { return true; }
            m_PlayerLoaded = true;
            return !IsPlayerReady() || SubmitGameCommand(GameLoop::Ready{});
        default: return true;
    }
}

void PlaySession::RunPlayLoop() {
    KeepAliveState KeepAlive{Clock::now() + KeepAliveInterval, std::nullopt};
    PacketReader   Reader(m_Packets.Framing);
    auto           PacketDeadline = Clock::time_point::max();
    auto           IdleDeadline   = Clock::now() + PlayIdleTimeout;

    // 检查超时 ->  尝试发送+领取Game执行结果 -> 没有待领取结果时 处理方块更新+处理玩法 -> 处理定时任务 -> 尝试读取新的包 -> 等待

    while (true) {
        if (Clock::now() >= IdleDeadline) {
            std::cerr << "Play connection inactive for " << m_Username << '\n';
            return;
        }
        if (!CheckPlayReadDeadlines(Clock::now(), PacketDeadline)) { return; }

        if (!FlushPlayOutput() || !CompleteGameCommand()) { return; }

        //* 自己的操作结果先入队，再读世界最新值，避免旧的预测修正覆盖较新的广播。

        if (!m_GameResult.valid() && !SendPendingBlockUpdates()) { return; }  // 没有尚未领取的游戏结果时，才处理待发送的方块更新
        if (!m_GameResult.valid() && !m_DeferredPackets.empty()) {
            // 暂存队列里取出最早收到的一个玩法包来处理
            auto Packet = std::move(m_DeferredPackets.front());
            m_DeferredPackets.pop_front();
            m_DeferredBytes -= Packet.Payload.size();
            if (!DispatchPlayPacket(Packet.Id, Packet.Payload)) { return; }
        }
        // 处理定时任务
        if (!QueueDuePlayPackets(Clock::now(), KeepAlive)) { return; }
        if (IsPlayerReady() && Clock::now() >= m_NextPlayerSync) {
            m_NextPlayerSync = Clock::now() + PlayerSyncInterval;
            if (!m_PlayerReplication.Sync(m_Outbox, m_Players, *m_EntityId, m_View)) { return; }
            if (m_PlayerReplication.HasVisibleDrops() && !m_GameResult.valid() && m_DeferredPackets.empty() &&
                !SubmitGameCommand(GameLoop::CollectNearby{})) {  // 每一轮都判断一次是否可以吸附物品
                return;
            }
        }
        if (!CheckPlayReadDeadlines(Clock::now(), PacketDeadline)) { return; }

        // 预留一帧的空间；队列拥塞时让 TCP 暂存后续输入，游戏结果会唤醒会话继续读。
        const bool CanRead = m_DeferredPackets.size() < MaxDeferredPackets && m_DeferredBytes <= MaxDeferredBytes - PacketFraming::MaxPacketSize;
        if (CanRead) {
            switch (Reader.Read(m_Socket, MSG_DONTWAIT)) {
                case PacketReader::Result::Progress:
                    IdleDeadline = Clock::now() + PlayIdleTimeout;
                    // 同一包的长度前缀和包体共用从首字节起算的截止时间。
                    if (PacketDeadline == Clock::time_point::max() /*从未发送过*/) { PacketDeadline = Clock::now() + PlayPacketReadTimeout; }
                    continue;
                case PacketReader::Result::Complete: {
                    IdleDeadline = Clock::now() + PlayIdleTimeout;
                    if (!CheckPlayReadDeadlines(Clock::now(), PacketDeadline)) { return; }
                    const auto Packet = Reader.TakePacket();
                    if (Packet == std::nullopt || !ReceivePlayPacket(Packet->Id, Packet->Payload, KeepAlive)) { return; }
                    PacketDeadline = Clock::time_point::max();
                    continue;
                }
                case PacketReader::Result::Interrupted: continue;
                case PacketReader::Result::Failed: return;
                case PacketReader::Result::WouldBlock: break;
            }
        }

        // 如果下一轮马上有事可做，就跳过下面的 poll()，直接回到循环开头。
        if (!m_GameResult.valid() && !m_DeferredPackets.empty()) { continue; }

        const auto WakeTime   = std::min(IdleDeadline, NextPlayWakeTime(PacketDeadline, KeepAlive));
        const auto BeforePoll = Clock::now();
        if (WakeTime <= BeforePoll) { continue; }
        const auto Timeout = static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(WakeTime - BeforePoll).count());

        const bool HasOutput    = !m_ChunkOutbox.Empty() || !m_Outbox.Empty();
        // 即使玩法包队列已满，也继续监听对端关闭发送方向（TCP FIN）。
        const auto SocketEvents = static_cast<short>(POLLRDHUP | (CanRead ? POLLIN : 0) | (HasOutput ? POLLOUT : 0));
        pollfd     Events[]{{m_Socket, SocketEvents, 0}, {m_Wakeup->Fd(), POLLIN, 0}};
        const auto PollResult = poll(Events, 2, Timeout);
        if ((PollResult < 0) && (errno != EINTR)) { return; }
        if ((PollResult > 0) && (((Events[0].revents | Events[1].revents) & (POLLERR | POLLNVAL)) != 0)) { return; }
        if (PollResult > 0 && !CanRead && (Events[0].revents & (POLLRDHUP | POLLHUP))) {  // 暂停读包期间，发现客户端挂断
            std::cerr << "Play peer closed while reads were paused for " << m_Username << '\n';
            return;
        }
        if (PollResult > 0 && (Events[1].revents & POLLIN) && !m_Wakeup->Consume()) { return; }  // 内部唤醒通知读取失败
    }
}
