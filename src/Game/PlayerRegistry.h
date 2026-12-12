#pragma once

#include "../World/PlayerPose.h"
#include "CreativeHotbar.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

using PlayerUuid = std::array<std::uint8_t, 16>;

struct PlayerProfile {
    PlayerUuid  Uuid;
    std::string Username;
};

struct DroppedItem {
    PlayerUuid    Uuid;
    PlayerPose    Pose;
    HotbarItem    Stack;
    std::uint64_t PickupTick;
};

struct PlayerSnapshot {
    PlayerProfile Profile;
    PlayerPose    Pose;
    HotbarItem    MainHand;
};

// 全服玩家状态表
class PlayerRegistry {
   public:
    struct Snapshot {
        std::uint64_t                                    Revision;
        std::unordered_map<std::int32_t, PlayerSnapshot> Players;  //<EntityId, PlayerSnapshot>
        std::unordered_map<std::int32_t, DroppedItem>    Drops;
    };

    /**
     * @brief 注册已登录玩家并分配唯一的实体 ID。
     *
     * 实体 ID 从 1 开始单调分配，已分配的 ID 不会复用。新注册玩家暂不公开
     * 位置，只有调用 `PublishState` 后才可能出现在其他连接的快照中。
     * 同一 UUID 或用户名同时只能存在一个注册项。
     *
     * @param a_Profile 玩家 UUID 和用户名。
     * @return 成功时返回新实体 ID；UUID 已注册或实体 ID 已耗尽时返回
     *         `std::nullopt`。
     * @note 该函数由 `m_Mutex` 保护，可从多个连接线程调用。
     */
    std::optional<std::int32_t> Register(PlayerProfile a_Profile);

    [[nodiscard]] bool IsRegistered(const PlayerProfile& a_Profile) const;

    /**
     * @brief 从注册表移除玩家并释放其身份。
     *
     * 如果该玩家此前已发布位置，则同时递增全局修订号，使其他连接的下一份
     * 快照能够观察到玩家消失。未知实体 ID 会被安全忽略。
     *
     * @param a_EntityId 要移除的玩家实体 ID。
     * @note 该函数由 `m_Mutex` 保护，可从多个连接线程调用。
     */
    void Remove(std::int32_t a_EntityId);

    /**
     * @brief 发布玩家姿态和主手物品，供其他连接同步。
     *
     * 首次发布或任一字段变化时递增全局修订号。
     *
     * @param [in] a_EntityId 已注册玩家的实体 ID。
     * @param [in] a_Pose 玩家最新姿态。
     * @param [in] a_MainHand 玩家当前选中槽位中的物品。
     * @pre `a_EntityId` 必须存在于注册表中。
     * @throws std::out_of_range 当实体 ID 未注册时由内部 `unordered_map::at`
     *         抛出。
     * @note 该函数由 `m_Mutex` 保护，可从多个连接线程调用。
     */
    void PublishState(const std::int32_t a_EntityId, const PlayerPose& a_Pose, const HotbarItem a_MainHand);

    /**
     * @brief 获取自指定修订号以来发生变化的全量玩家快照。
     *
     * 快照只包含已经发布位置且不属于观察者自身的玩家。若
     * `a_KnownRevision` 与当前修订号相同，则返回 `std::nullopt`；传入空值
     * 或旧修订号时返回包含当前修订号的全量快照。
     *
     * @param [in] a_KnownRevision 观察者已经处理过的修订号；空值表示强制获取快照。
     * @param [in] a_ViewerId 观察者自身的实体 ID，该玩家不会出现在结果中。
     * @return 修订号已变化时返回快照，否则返回 `std::nullopt`。
     * @note 该函数由 `m_Mutex` 保护，快照内容在解锁后由调用方独立持有。
     */
    std::optional<Snapshot> SnapshotIfChanged(const std::optional<std::uint64_t> a_KnownRevision, const std::int32_t a_ViewerId) const;

    bool SpawnDrop(const PlayerPose& a_Pose, HotbarItem a_Stack, std::uint64_t a_Tick);
    bool CollectNearby(const PlayerPose& a_Pose, CreativeHotbar& a_Hotbar, std::uint64_t a_Tick);

    // 玩家首次发布姿态后计为在线。
    [[nodiscard]] std::size_t OnlineCount() const;

   private:
    // 调用方持有 m_Mutex。
    bool HasMatchingIdentity(const PlayerProfile& a_Profile) const;

    struct Entry {
        PlayerProfile             Profile;
        std::optional<PlayerPose> Pose;  // 玩家完成传送并加载世界后才公开位置。
        HotbarItem                MainHand{};
    };

    mutable std::mutex                            m_Mutex;
    std::unordered_map<std::int32_t, Entry>       m_Players;
    std::unordered_map<std::int32_t, DroppedItem> m_Drops;
    std::uint32_t                                 m_NextEntityId = 1;  // 为每个实体(包括掉落物)分配的ID池
    std::uint64_t                                 m_Revision     = 0;  // 修订号
};

// TODO: 目前还有一个问题就是掉落物是没有物理碰撞箱和动画的，比如在空中丢一个方块出去并不会按照抛物线掉落