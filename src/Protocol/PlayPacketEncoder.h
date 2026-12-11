#pragma once

#include "../World/BlockPosition.h"
#include "../World/PlayerPose.h"

#include <cstdint>
#include <cstddef>
#include <string_view>
#include <vector>

struct HotbarItem;
enum class BlockType : std::uint8_t;

namespace Protocol774 {

// 下列函数返回包含包 ID 的 Play 阶段载荷。

std::vector<std::uint8_t> BuildPlayLoginPayload(std::int32_t a_EntityId, std::uint32_t a_ViewDistance);
std::vector<std::uint8_t> BuildCreativeAbilitiesPayload();
std::vector<std::uint8_t> BuildSpawnPositionPayload(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z);
std::vector<std::uint8_t> BuildPlayerPositionPayload(std::uint32_t a_TeleportId, const PlayerPose& a_Pose);
std::vector<std::uint8_t> BuildStartWaitingForLevelChunksPayload();
std::vector<std::uint8_t> BuildViewPositionPayload(std::int32_t a_ChunkX, std::int32_t a_ChunkZ);
std::vector<std::uint8_t> BuildUnloadChunkPayload(std::int32_t a_ChunkX, std::int32_t a_ChunkZ);
std::vector<std::uint8_t> BuildChunkBatchStartPayload();
std::vector<std::uint8_t> BuildChunkBatchFinishedPayload(std::uint32_t a_ChunkCount);
std::vector<std::uint8_t> BuildKeepAlivePayload(std::uint64_t a_Id);
std::vector<std::uint8_t> BuildPlayDisconnectPayload(std::string_view a_Reason);
std::vector<std::uint8_t> BuildBlockUpdatePayload(BlockPosition a_Position, BlockType a_Block);
std::vector<std::uint8_t> BuildInventorySlotPayload(std::size_t a_Slot, HotbarItem a_Item);
std::vector<std::uint8_t> BuildSelectedSlotPayload(std::size_t a_Slot);
std::vector<std::uint8_t> BuildBlockChangedAckPayload(std::uint32_t a_Sequence);

}  // namespace Protocol774
