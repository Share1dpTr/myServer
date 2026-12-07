#include "PlayerRegistry.h"

#include <algorithm>
#include <iostream>
#include <limits>
#include <utility>

std::optional<std::int32_t> PlayerRegistry::Register(PlayerProfile a_Profile) {
    const std::lock_guard Lock(m_Mutex);
    if (m_NextEntityId > std::numeric_limits<std::int32_t>::max()) { return std::nullopt; }
    if (HasMatchingIdentity(a_Profile)) {
        std::cerr << "Rejected Play join for " << a_Profile.Username << ": player already registered\n";
        return std::nullopt;
    }

    const auto EntityId = static_cast<std::int32_t>(m_NextEntityId++);
    m_Players.emplace(EntityId, Entry{std::move(a_Profile), std::nullopt});
    return EntityId;
}

bool PlayerRegistry::IsRegistered(const PlayerProfile& a_Profile) const {
    const std::lock_guard Lock(m_Mutex);
    return HasMatchingIdentity(a_Profile);
}

bool PlayerRegistry::HasMatchingIdentity(const PlayerProfile& a_Profile) const {
    return std::ranges::any_of(m_Players, [&](const auto& Player) {
        const auto& Profile = Player.second.Profile;
        return Profile.Uuid == a_Profile.Uuid || Profile.Username == a_Profile.Username;
    });
}

void PlayerRegistry::Remove(std::int32_t a_EntityId) {
    const std::lock_guard Lock(m_Mutex);
    const auto            Player = m_Players.find(a_EntityId);
    if (Player == m_Players.end()) { return; }

    if (Player->second.Pose) { ++m_Revision; }
    m_Players.erase(Player);
}

void PlayerRegistry::PublishState(const std::int32_t a_EntityId, const PlayerPose& a_Pose, const HotbarItem a_MainHand) {
    const std::lock_guard Lock(m_Mutex);
    auto&                 Player = m_Players.at(a_EntityId);
    if (Player.Pose == a_Pose && Player.MainHand == a_MainHand) { return; }

    Player.Pose     = a_Pose;
    Player.MainHand = a_MainHand;
    ++m_Revision;
}

std::optional<PlayerRegistry::Snapshot> PlayerRegistry::SnapshotIfChanged(const std::optional<std::uint64_t> a_KnownRevision,
                                                                          const std::int32_t                 a_ViewerId) const {
    const std::lock_guard Lock(m_Mutex);
    if (a_KnownRevision == m_Revision) { return std::nullopt; }  // 修订号相同表示玩家状态未改变

    Snapshot Result{m_Revision, {}};
    for (const auto& [EntityId, Player] : m_Players) {
        if ((EntityId != a_ViewerId) && Player.Pose != std::nullopt) {
            Result.Players.emplace(EntityId, PlayerSnapshot{Player.Profile, *Player.Pose, Player.MainHand});
        }
    }
    return Result;
}

std::size_t PlayerRegistry::OnlineCount() const {
    const std::lock_guard Lock(m_Mutex);
    return static_cast<std::size_t>(std::ranges::count_if(m_Players, [](const auto& a_Player) { return a_Player.second.Pose.has_value(); }));
}
