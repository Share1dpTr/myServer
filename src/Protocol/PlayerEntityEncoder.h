#pragma once

#include "../Game/PlayerRegistry.h"

#include <vector>

namespace Protocol774 {

std::vector<std::uint8_t> BuildPlayerInfoPayload(const PlayerProfile& a_Profile);
std::vector<std::uint8_t> BuildRemovePlayerInfoPayload(const PlayerUuid& a_Uuid);
std::vector<std::uint8_t> BuildSpawnPlayerPayload(std::int32_t a_EntityId, const PlayerSnapshot& a_Player);
std::vector<std::uint8_t> BuildMainHandEquipmentPayload(std::int32_t a_EntityId, HotbarItem a_Item);
std::vector<std::uint8_t> BuildPlayerMovementPayload(std::int32_t a_EntityId, const PlayerPose& a_Pose);
std::vector<std::uint8_t> BuildPlayerHeadYawPayload(std::int32_t a_EntityId, float a_Yaw);
std::vector<std::uint8_t> BuildRemoveEntityPayload(std::int32_t a_EntityId);

std::vector<std::uint8_t> BuildSpawnDropPayload(std::int32_t a_EntityId, const DroppedItem& a_Drop);
std::vector<std::uint8_t> BuildDropMetadata(std::int32_t a_EntityId, HotbarItem a_Item);

}  // namespace Protocol774
