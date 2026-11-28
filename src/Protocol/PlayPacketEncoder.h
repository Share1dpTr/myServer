#pragma once

#include <cstdint>
#include <vector>

namespace Protocol774 {

// 下列函数返回包含包 ID 的 Play 阶段载荷。

std::vector<std::uint8_t> BuildPlayLoginPayload(std::uint32_t a_ViewDistance);
std::vector<std::uint8_t> BuildSpawnPositionPayload(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z);
std::vector<std::uint8_t> BuildPlayerPositionPayload(std::uint32_t a_TeleportId, double a_X, double a_Y, double a_Z);
std::vector<std::uint8_t> BuildStartWaitingForLevelChunksPayload();
std::vector<std::uint8_t> BuildViewPositionPayload(std::int32_t a_ChunkX, std::int32_t a_ChunkZ);
std::vector<std::uint8_t> BuildUnloadChunkPayload(std::int32_t a_ChunkX, std::int32_t a_ChunkZ);
std::vector<std::uint8_t> BuildChunkBatchStartPayload();
std::vector<std::uint8_t> BuildChunkBatchFinishedPayload(std::uint32_t a_ChunkCount);
std::vector<std::uint8_t> BuildKeepAlivePayload(std::uint64_t a_Id);

}  // namespace Protocol774
