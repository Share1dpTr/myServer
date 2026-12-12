#pragma once

#include "../Game/PlayerRegistry.h"

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>

class ChunkView;
class PlayOutbox;

//* 向 PlayerReplication 更新状态发生在 PlayLoop 里

/**
 * @brief 玩家状态同步器
 *
 * 负责把其他玩家的状态同步给当前客户端。每个连接都有自己的实例，因为不同客户端看到的玩家不一样。
 *
 */
class PlayerReplication {
   public:
    /**
     * @brief 将当前客户端视野内其他玩家的状态变化同步到当前客户端
     *
     * 修订号未改变时直接返回，否则先移除不可见的玩家，再添加新可见的玩家或更新仍可见玩家的姿态和装备。
     *
     * @param [out] a_Outbox 当前客户端的出站队列，将更新结果写入到队列中
     * @param [in] a_Players 全服玩家快照的注册表
     * @param [in] a_ViewerId 当前客户端的实体 ID，用于从快照中排除自己
     * @param [in] a_View 当前客户端的区块视野
     * @return 无需发包或所有更新成功入队时返回 true。任一入队失败时返回 false
     *
     */
    [[nodiscard]] bool Sync(PlayOutbox& a_Outbox, const PlayerRegistry& a_Players, const std::int32_t a_ViewerId, const ChunkView& a_View);

    bool HasVisibleDrops() const { return !m_VisibleDrops.empty(); }

    // 触发强制同步
    void InvalidateVisibility();

   private:
    std::unordered_map<std::int32_t, std::uint32_t>  m_VisibleDrops;  // 已发送的实体 ID 和数量
    std::unordered_map<std::int32_t, PlayerSnapshot> m_VisiblePlayers;      // 本连接可见的玩家状态
    std::optional<std::uint64_t>                     m_SeenPlayerRevision;  // 修订号，每次同步都要从 `PlayerRegistry` 获取；空值表示下次强制同步。
};
