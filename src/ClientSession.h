#pragma once

#include "Game/CreativeHotbar.h"
#include "Protocol/ChunkView.h"
#include "World/PlayerPose.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

// 每个连接独立持有的玩家和视区状态，生命周期与连接一致
struct ClientSession {
    std::string                  Username;
    std::array<std::uint8_t, 16> PlayerUUID{};
    PlayerPose                   Pose;
    std::optional<std::uint32_t> PendingTeleportId;  // 等待客户端确认的传送 ID，空值表示没有待确认的传送。
    ChunkView                    View;               // 单个连接的视区中心、已发送区块和待发批次
    CreativeHotbar               Hotbar;             // 创造模式快捷栏及当前选中的槽位。
};
