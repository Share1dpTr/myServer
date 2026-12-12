#include "GameLoop.h"

#include "../World/BlockUpdateSubscription.h"
#include "../World/FlatWorld.h"
#include "../World/World.h"
#include "BlockInteraction.h"

#include <chrono>
#include <cmath>
#include <exception>
#include <iostream>
#include <numbers>
#include <type_traits>
#include <utility>

namespace {
using Clock                         = std::chrono::steady_clock;
constexpr auto        TickInterval  = std::chrono::milliseconds(50);
constexpr std::size_t MaxQueuedJobs = 4096;

PlayerPose SpawnPose() {
    return {FlatWorld::SpawnX + 0.5, FlatWorld::SpawnY, FlatWorld::SpawnZ + 0.5};
}

}  // namespace

GameLoop::GameLoop(std::shared_ptr<World> a_World, std::shared_ptr<PlayerRegistry> a_Players, std::optional<PlayerStateStorage> a_PlayerStorage)
    : m_World(std::move(a_World)),
      m_Players(std::move(a_Players)),
      m_PlayerStorage(std::move(a_PlayerStorage)),
      m_Thread([this](std::stop_token Stop) { Run(Stop); }) {}

bool GameLoop::Enqueue(std::function<void()> a_Job, bool a_Cleanup) {
    {
        const std::lock_guard Lock(m_Mutex);
        if (!a_Cleanup && m_Jobs.size() >= MaxQueuedJobs) { return false; }
        m_Jobs.push_back(std::move(a_Job));
    }
    m_JobAvailable.notify_one();
    return true;
}

// 玩家加入时创建ID
std::optional<GameLoop::JoinedPlayer> GameLoop::Join(PlayerProfile a_Profile) {
    auto Job = std::make_shared<std::packaged_task<std::optional<JoinedPlayer>()>>(
        [this, Profile = std::move(a_Profile)]() mutable -> std::optional<JoinedPlayer> {
            const auto Uuid = Profile.Uuid;
            const auto Id   = m_Players->Register(std::move(Profile));
            if (Id == std::nullopt) { return std::nullopt; }

            PlayerStateStorage::State State{SpawnPose(), {}};
            if (m_PlayerStorage != std::nullopt) {
                try {
                    State = m_PlayerStorage->Load(Uuid).value_or(State);
                } catch (const std::exception& Error) { std::cerr << "Could not restore player save; using defaults: " << Error.what() << '\n'; }
            }
            m_State.emplace(*Id, Player{Uuid, State.Pose, State.Hotbar});
            return JoinedPlayer{*Id, State.Pose, State.Hotbar};
        });
    auto Result = Job->get_future();
    if (!Enqueue([Job] { (*Job)(); })) { return std::nullopt; }
    return Result.get();
}

void GameLoop::Leave(std::int32_t a_EntityId) {
    Enqueue(
        [this, a_EntityId] {
            const auto Entry = m_State.find(a_EntityId);
            if (Entry == m_State.end()) { return; }
            const auto& Player = Entry->second;
            if (m_PlayerStorage && Player.SaveChanged) {
                try {
                    m_PlayerStorage->Save(Player.Uuid, Player.Pose, Player.Hotbar);
                } catch (const std::exception& Error) { std::cerr << "Could not save player state: " << Error.what() << '\n'; }
            }
            m_State.erase(Entry);
            m_Players->Remove(a_EntityId);
        },
        true);
}

std::future<GameLoop::Result> GameLoop::Submit(std::int32_t a_EntityId, Command a_Command, std::function<void()> a_Wakeup) {
    auto Job =
        std::make_shared<std::packaged_task<Result()>>([this, a_EntityId, Command = std::move(a_Command)] { return Execute(a_EntityId, Command); });
    auto Result = Job->get_future();
    if (!Enqueue([Job, Wakeup = std::move(a_Wakeup)] {
            (*Job)();
            Wakeup();
        })) {
        return {};
    }
    return Result;
}

void GameLoop::Run(std::stop_token a_Stop) {
    auto NextTick = Clock::now() + TickInterval;
    while (!a_Stop.stop_requested()) {
        std::function<void()> Job;
        {
            // 游戏现在每Tick至少处理一次事件
            std::unique_lock Lock(m_Mutex);
            const bool       HasJob = m_JobAvailable.wait_until(Lock, a_Stop, NextTick, [this] { return !m_Jobs.empty(); });

            if (a_Stop.stop_requested()) { break; }
            if (HasJob && Clock::now() < NextTick) {  // 服务器忙时会丢弃超时事件
                Job = std::move(m_Jobs.front());
                m_Jobs.pop_front();
            }
        }
        if (Job) {
            // 命令在两刻之间立即处理，不必等到下一刻。
            Job();
            continue;
        }

        m_World->Tick();
        const auto Finished = Clock::now();
        // 跳过超时的时间点，不连续补跑，也不改变 50 ms 的调度基准。
        NextTick += ((Finished - NextTick) / TickInterval + 1) * TickInterval;
    }
}

GameLoop::Result GameLoop::Execute(std::int32_t a_EntityId, const Command& a_Command) {
    auto&  Player = m_State.at(a_EntityId);
    Result Output{};
    std::visit(
        [&](const auto& Command) {
            using Type = std::decay_t<decltype(Command)>;
            if constexpr (std::is_same_v<Type, Ready>) {
                Player.Ready = true;
            } else if constexpr (std::is_same_v<Type, Move>) {
                Player.SaveChanged |= Player.Pose.X != Command.Pose.X || Player.Pose.Y != Command.Pose.Y || Player.Pose.Z != Command.Pose.Z ||
                                      Player.Pose.Yaw != Command.Pose.Yaw || Player.Pose.Pitch != Command.Pose.Pitch;
                Player.Pose = Command.Pose;
                Output.Pose = Player.Pose;
            } else if constexpr (std::is_same_v<Type, SelectSlot>) {
                Player.SaveChanged |= Player.Hotbar.SelectedSlot != Command.Slot;
                Player.Hotbar.SelectedSlot = Command.Slot;
            } else if constexpr (std::is_same_v<Type, SetSlot>) {
                Player.SaveChanged |= Player.Hotbar.Items[Command.Slot] != Command.Item;
                Player.Hotbar.Items[Command.Slot] = Command.Item;
            } else if constexpr (std::is_same_v<Type, Drop>) {
                auto& Stack = Player.Hotbar.Items[Player.Hotbar.SelectedSlot];
                if (!Player.Ready || Stack.Untracked) { return; }
                if (Stack.Count != 0) {
                    auto         DropPose = Player.Pose;
                    const double Angle    = DropPose.Yaw * (std::numbers::pi / 180.0);
                    DropPose.X -= std::sin(Angle) * 0.7;
                    DropPose.Z += std::cos(Angle) * 0.7;
                    HotbarItem Dropped = Stack;
                    if (!Command.WholeStack) { Dropped.Count = 1; }
                    if (m_Players->SpawnDrop(DropPose, Dropped, m_World->AgeInTicks())) {
                        Stack.Count -= Dropped.Count;
                        if (!Stack.Count) { Stack = {}; }
                        Player.SaveChanged = true;
                    }
                }
                Output.UpdatedSlots[Player.Hotbar.SelectedSlot] = Stack;
            } else if constexpr (std::is_same_v<Type, CollectNearby>) {
                const auto Before = Player.Hotbar.Items;
                if (!Player.Ready || !m_Players->CollectNearby(Player.Pose, Player.Hotbar, m_World->AgeInTicks())) { return; }
                Player.SaveChanged = true;
                for (std::size_t Slot = 0; Slot < Before.size(); ++Slot) {
                    if (Before[Slot] != Player.Hotbar.Items[Slot]) { Output.UpdatedSlots[Slot] = Player.Hotbar.Items[Slot]; }
                }
            } else if constexpr (std::is_same_v<Type, PickBlock>) {
                const auto Item = BlockInteraction::PickBlockInCreative(*m_World, Player.Pose, Command.Position);
                if (Item.Block == BlockType::Air) { return; }
                const auto Slot    = Player.Hotbar.SlotForPick(Item);
                auto&      Stack   = Player.Hotbar.Items[Slot];
                const bool Changed = Stack.Block != Item.Block;
                if (Changed) { Stack = Item; }
                Output.Picked = SlotChange{Slot, Stack, Changed};
                Player.SaveChanged |= Output.Picked->Changed || Player.Hotbar.SelectedSlot != Slot;
                Player.Hotbar.SelectedSlot = Slot;
            } else if constexpr (std::is_same_v<Type, BlockAction>) {
                if (Command.Apply) {
                    if (Command.Target) {
                        (void)BlockInteraction::TryPlaceBlockInCreative(*m_World, Player.Pose, Command.Clicked, *Command.Target,
                                                                        Player.Hotbar.MainHand(), Command.Source.get());
                    } else {
                        (void)BlockInteraction::TryBreakBlockInCreative(*m_World, Player.Pose, Command.Clicked, Command.Source.get());
                    }
                }
                const std::array Positions{Command.Clicked, Command.Target.value_or(Command.Clicked)};
                for (std::size_t Index = 0; Index < Positions.size(); ++Index) {
                    if (!Command.SendState[Index]) { continue; }
                    const auto Position = Positions[Index];
                    if (const auto Block = m_World->GetBlock(Position.X, Position.Y, Position.Z)) {
                        Output.Blocks[Index] = BlockState{Position, *Block};
                    }
                }
                Output.Sequence = Command.Sequence;
            }
        },
        a_Command);
    if (Player.Ready) { m_Players->PublishState(a_EntityId, Player.Pose, Player.Hotbar.MainHand()); }
    return Output;
}
