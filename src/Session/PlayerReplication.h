#pragma once

#include "../Game/PlayerRegistry.h"

#include <cstdint>
#include <optional>
#include <unordered_map>

class ChunkView;
class PlayOutbox;

// 负责把其他玩家的状态同步给当前客户端。每个连接都有自己的实例，因为不同客户端看到的玩家不一样。
class PlayerReplication {
   public:
    /**
     * @brief 将当前客户端视野内其他玩家的状态变化同步到当前客户端
     *
     * 全服快照修订号变化或可见性失效后，按已纳入区块发送顺序的视野筛选玩家，
     * 并与上次入队的状态比较。先移除不可见的玩家，再添加新可见的玩家或更新仍可见玩家的姿态和装备。
     *
     * @param a_Outbox 当前客户端的出站队列；本函数只入队，不直接写 socket。
     * @param a_Players 提供全服玩家快照的注册表。
     * @param a_ViewerId 当前客户端的实体 ID，用于从快照中排除自己。
     * @param a_View 当前客户端的区块视野。
     * @return 无需发包或所有更新成功入队时返回 true。任一入队失败时返回 false；
     *         此时可能已有部分更新入队，调用方应结束连接，不应重试。
     */
    [[nodiscard]] bool Sync(PlayOutbox& a_Outbox, PlayerRegistry& a_Players, std::int32_t a_ViewerId, const ChunkView& a_View);

    // 触发强制同步
    void InvalidateVisibility();

   private:
    std::unordered_map<std::int32_t, PlayerSnapshot> m_VisiblePlayers;      // 上次成功入队的可见玩家状态。
    std::optional<std::uint64_t>                     m_SeenPlayerRevision;  // 最近一次处理过的全服玩家快照修订号；空值表示下次强制同步。
};
