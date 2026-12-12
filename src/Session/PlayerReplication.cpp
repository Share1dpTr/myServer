#include "PlayerReplication.h"

#include "../Protocol/PlayerEntityEncoder.h"
#include "ChunkView.h"
#include "PlayOutbox.h"

#include <utility>

bool PlayerReplication::Sync(PlayOutbox& a_Outbox, const PlayerRegistry& a_Players, const std::int32_t a_ViewerId, const ChunkView& a_View) {
    auto Snapshot = a_Players.SnapshotIfChanged(m_SeenPlayerRevision, a_ViewerId);
    if (Snapshot == std::nullopt) { return true; }  // 全局玩家快照没有改变

    auto& Players = Snapshot->Players;
    std::erase_if(Players, [&a_View](const auto& a_Player) {
        const auto& Pose = a_Player.second.Pose;
        return !a_View.HasSentChunk(ChunkFromPosition(Pose.X, Pose.Z));
    });

    // 先移除消失的实体，允许同一个 UUID 断线重连后使用新的实体 ID。
    for (const auto& [EntityId, Player] : m_VisiblePlayers) {
        if (Players.contains(EntityId)) { continue; }
        if (!a_Outbox.Enqueue(Protocol774::BuildRemoveEntityPayload(EntityId)) ||
            !a_Outbox.Enqueue(Protocol774::BuildRemovePlayerInfoPayload(Player.Profile.Uuid))) {
            return false;
        }
    }

    for (const auto& [EntityId, Player] : Players) {
        const auto Previous     = m_VisiblePlayers.find(EntityId);
        const bool NewlyVisible = Previous == m_VisiblePlayers.end();
        if (NewlyVisible) {
            // 客户端必须先收到与实体 UUID 对应的玩家资料。
            if (!a_Outbox.Enqueue(Protocol774::BuildPlayerInfoPayload(Player.Profile)) ||
                !a_Outbox.Enqueue(Protocol774::BuildSpawnPlayerPayload(EntityId, Player))) {
                return false;
            }
        } else if (Previous->second.Pose != Player.Pose) {
            if (!a_Outbox.Enqueue(Protocol774::BuildPlayerMovementPayload(EntityId, Player.Pose))) { return false; }
            if ((Previous->second.Pose.Yaw != Player.Pose.Yaw) &&
                !a_Outbox.Enqueue(Protocol774::BuildPlayerHeadYawPayload(EntityId, Player.Pose.Yaw))) {
                return false;
            }
        }
        if (NewlyVisible || Previous->second.MainHand != Player.MainHand) {
            if (!a_Outbox.Enqueue(Protocol774::BuildMainHandEquipmentPayload(EntityId, Player.MainHand))) { return false; }
        }
    }

    // 更新凋落物
    decltype(m_VisibleDrops) VisibleDrops;
    for (const auto& [Id, Drop] : Snapshot->Drops) {
        if (!a_View.HasSentChunk(ChunkFromPosition(Drop.Pose.X, Drop.Pose.Z))) { continue; }
        VisibleDrops.emplace(Id, Drop.Stack.Count);
        const auto Previous = m_VisibleDrops.find(Id);
        if (Previous == m_VisibleDrops.end()) {
            if (!a_Outbox.Enqueue(Protocol774::BuildSpawnDropPayload(Id, Drop))) { return false; }
        } else if (Previous->second == Drop.Stack.Count) {
            continue;
        }
        if (!a_Outbox.Enqueue(Protocol774::BuildDropMetadata(Id, Drop.Stack))) { return false; }
    }
    for (const auto& [Id, Count] : m_VisibleDrops) {
        if (!VisibleDrops.contains(Id) && !a_Outbox.Enqueue(Protocol774::BuildRemoveEntityPayload(Id))) { return false; }
    }
    m_VisibleDrops       = std::move(VisibleDrops);
    m_VisiblePlayers     = std::move(Players);
    m_SeenPlayerRevision = Snapshot->Revision;
    return true;
}

void PlayerReplication::InvalidateVisibility() {
    m_SeenPlayerRevision.reset();
}
