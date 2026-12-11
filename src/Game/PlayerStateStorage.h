#pragma once

#include "PlayerRegistry.h"

#include <filesystem>
#include <optional>

// 由游戏线程调用；世界目录由 ChunkStorage 保证独占。
class PlayerStateStorage {
   public:
    struct State {
        PlayerPose Pose;
        CreativeHotbar Hotbar;
    };

    explicit PlayerStateStorage(const std::filesystem::path& a_WorldDirectory);

    [[nodiscard]] std::optional<State> Load(const PlayerUuid& a_Uuid) const;
    void Save(const PlayerUuid& a_Uuid, const PlayerPose& a_Pose, const CreativeHotbar& a_Hotbar) const;

   private:
    [[nodiscard]] std::filesystem::path PathFor(const PlayerUuid& a_Uuid) const;

    std::filesystem::path m_Directory;
};
