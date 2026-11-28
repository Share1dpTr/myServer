#pragma once

#include "Protocol/ChunkBatchScheduler.h"
#include "World/ChunkCoordinates.h"
#include "World/PlayerPose.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// 每个连接独立持有的玩家和视区状态，生命周期与连接一致。
struct ClientSession {
    std::string                   Username;
    std::array<std::uint8_t, 16>  PlayerUUID{};
    PlayerPose                    Pose;
    std::optional<std::uint32_t>  PendingTeleportId;  ///< 等待客户端确认的传送 ID，空值表示没有待确认的传送。
    ChunkCoordinates              ViewCenter{};
    std::vector<ChunkCoordinates> SentChunks;  // 已经发送的区块
    ChunkBatchScheduler           ChunkBatches;
};
