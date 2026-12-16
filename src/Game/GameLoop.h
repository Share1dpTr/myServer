#pragma once

#include "../World/BlockPosition.h"
#include "PlayerRegistry.h"
#include "PlayerStateStorage.h"
#include "ServerMetrics.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <variant>

class World;
class BlockUpdateSubscription;

class GameLoop {
   public:
    struct Ready {};
    struct CollectNearby {};
    struct Move {
        PlayerPose Pose;
    };
    struct SelectSlot {
        std::size_t Slot;
    };
    struct SetSlot {
        std::size_t Slot;
        HotbarItem  Item;
    };
    struct Drop {
        bool WholeStack;  // true表示一次性丢弃一组
    };
    struct PickBlock {
        BlockPosition Position;
    };
    struct BlockAction {
        BlockPosition                            Clicked;
        std::optional<BlockPosition>             Target;  // 有落点为放置，否则为破坏。
        bool                                     Apply;
        std::array<bool, 2>                      SendState;
        std::uint32_t                            Sequence;
        std::shared_ptr<BlockUpdateSubscription> Source;
    };
    using Command = std::variant<Ready, Move, SelectSlot, SetSlot, Drop, CollectNearby, PickBlock, BlockAction>;

    struct SlotChange {
        std::size_t Slot;
        HotbarItem  Item;
        bool        Changed;
    };
    struct BlockState {
        BlockPosition Position;
        BlockType     Block;
    };
    struct Result {                                                             // 游戏线程处理完一条命令后，交给 `Connection` 线程的数据
        std::optional<PlayerPose>                                        Pose;  // 移动命令处理后的玩家姿态
        std::array<std::optional<HotbarItem>, CreativeHotbar::SlotCount> UpdatedSlots{};
        std::optional<SlotChange>                                        Picked;    // 中键选取方块的结果
        std::array<std::optional<BlockState>, 2>                         Blocks;    // 最多两个要回传的方块状态，对应[点击或破坏的方块，放置的方块]
        std::optional<std::uint32_t>                                     Sequence;  // 客户端发来的方块操作序号
    };

    struct JoinedPlayer {
        std::int32_t   EntityId;
        PlayerPose     Pose;
        CreativeHotbar Hotbar;
    };

    GameLoop(std::shared_ptr<World>            a_World,
             std::shared_ptr<PlayerRegistry>   a_Players,
             std::optional<PlayerStateStorage> a_PlayerStorage = std::nullopt);
    ~GameLoop() = default;

    std::optional<JoinedPlayer>       Join(PlayerProfile a_Profile);
    void                              Leave(std::int32_t a_EntityId);
    [[nodiscard]] std::future<Result> Submit(std::int32_t a_EntityId, Command a_Command, std::function<void()> a_Wakeup);

   private:
    struct Player {
        PlayerUuid     Uuid;
        PlayerPose     Pose;
        CreativeHotbar Hotbar;
        bool           Ready       = false;
        bool           SaveChanged = false;
    };

    bool   Enqueue(std::function<void()> a_Job, bool a_Cleanup = false);
    void   Run(std::stop_token a_Stop);
    void   LogMetrics(const ServerMetrics::Report& a_Report);
    Result Execute(std::int32_t a_EntityId, const Command& a_Command);

    std::shared_ptr<World>                   m_World;    // 共享的世界对象
    std::shared_ptr<PlayerRegistry>          m_Players;  // 共享的玩家注册表
    std::optional<PlayerStateStorage>        m_PlayerStorage;
    std::unordered_map<std::int32_t, Player> m_State;           // 本线程维护的玩家状态表
    const bool                               m_MetricsEnabled;  // true表示开启性能监控
    std::mutex                               m_Mutex;
    std::deque<std::function<void()>>        m_Jobs;
    std::size_t                              m_QueuePeak    = 0;  // 与 m_Jobs 共用锁
    std::size_t                              m_RejectedJobs = 0;
    std::condition_variable_any              m_JobAvailable;
    std::jthread                             m_Thread;
};
