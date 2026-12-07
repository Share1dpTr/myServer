#include "PlayPacketEncoder.h"

#include "BlockPositionCodec.h"
#include "BlockItemEncoding.h"
#include "PacketEncoding.h"

#include <cstddef>

namespace {

using PacketEncoding::AppendByte;
using PacketEncoding::AppendFloat32;
using PacketEncoding::AppendFloat64;
using PacketEncoding::AppendInt32;
using PacketEncoding::AppendInt64;
using PacketEncoding::AppendString;
using PacketEncoding::AppendUInt64;
using PacketEncoding::AppendVarInt;

constexpr std::uint32_t ClientboundBlockChangedAck    = 0x04;
constexpr std::uint32_t ClientboundBlockUpdate        = 0x08;
constexpr std::uint32_t ClientboundChunkBatchFinished = 0x0b;
constexpr std::uint32_t ClientboundChunkBatchStart    = 0x0c;
constexpr std::uint32_t ClientboundDisconnect         = 0x20;
constexpr std::uint32_t ClientboundUnloadChunk        = 0x25;
constexpr std::uint32_t ClientboundGameEvent          = 0x26;
constexpr std::uint32_t ClientboundKeepAlive          = 0x2b;
constexpr std::uint32_t ClientboundLogin              = 0x30;
constexpr std::uint32_t ClientboundPlayerAbilities    = 0x3e;
constexpr std::uint32_t ClientboundPosition           = 0x46;
constexpr std::uint32_t ClientboundUpdateViewPosition = 0x5c;
constexpr std::uint32_t ClientboundSetHeldSlot         = 0x67;
constexpr std::uint32_t ClientboundSetPlayerInventory  = 0x6a;
constexpr std::uint32_t ClientboundSpawnPosition      = 0x5f;

constexpr std::uint8_t GameEventStartWaitingForLevelChunks = 13;
constexpr std::uint8_t CreativeGameMode                    = 1;
constexpr std::uint8_t CreativeAbilities                   = 0x01 | 0x04 | 0x08;  // 无敌、允许飞行、即时破坏。

}  // namespace

namespace Protocol774 {

std::vector<std::uint8_t> BuildPlayDisconnectPayload(std::string_view a_Reason) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundDisconnect);
    AppendByte(Payload, 8);  // 无根名称的 NBT 字符串。此处调用方只传入短 ASCII 文本。
    PacketEncoding::AppendUInt16(Payload, static_cast<std::uint16_t>(a_Reason.size()));
    Payload.insert(Payload.end(), a_Reason.begin(), a_Reason.end());
    return Payload;
}

std::vector<std::uint8_t> BuildPlayLoginPayload(std::int32_t a_EntityId, std::uint32_t a_ViewDistance) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundLogin);         // 数据包 ID：进入游戏（Login）。
    AppendInt32(Payload, a_EntityId);                // 当前玩家的实体 ID。
    AppendByte(Payload, 0);                          // 是否为极限模式；0 表示否。
    AppendVarInt(Payload, 3);                        // 服务端提供的维度数量。
    AppendString(Payload, "minecraft:overworld");    // 主世界维度。
    AppendString(Payload, "minecraft:the_end");      // 末地维度。
    AppendString(Payload, "minecraft:the_nether");   // 下界维度。
    AppendVarInt(Payload, 20);                       // 服务器声明的最大玩家数。
    AppendVarInt(Payload, a_ViewDistance);            // 客户端视距（区块）。
    AppendVarInt(Payload, 2);                        // 模拟距离（区块）。
    AppendByte(Payload, 0);                          // 是否隐藏调试信息；0 表示否。
    AppendByte(Payload, 1);                          // 是否允许显示重生屏幕；1 表示是。
    AppendByte(Payload, 0);                          // 是否启用受限合成；0 表示否。

    AppendVarInt(Payload, 0);                       // 当前维度在注册表中的索引。
    AppendString(Payload, "minecraft:overworld");   // 当前维度的名称。
    AppendInt64(Payload, 0);                        // 世界种子的哈希值。
    AppendByte(Payload, CreativeGameMode);          // 当前游戏模式。
    AppendByte(Payload, 0xff);                      // 前一游戏模式；-1 表示未知或无前一模式。
    AppendByte(Payload, 0);                         // 是否为调试世界；0 表示否。
    AppendByte(Payload, 1);                         // 是否为超平坦世界；1 表示是。
    AppendByte(Payload, 0);                         // 是否携带死亡位置；0 表示没有死亡位置。
    AppendVarInt(Payload, 0);                       // 地狱传送门冷却时间（游戏刻）。
    AppendVarInt(Payload, 63);                      // 海平面高度。
    AppendByte(Payload, 0);                         // 是否强制安全聊天；0 表示否。
    return Payload;
}

std::vector<std::uint8_t> BuildCreativeAbilitiesPayload() {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundPlayerAbilities);
    AppendByte(Payload, CreativeAbilities);
    AppendFloat32(Payload, 0.05F);  // 飞行速度。
    AppendFloat32(Payload, 0.1F);   // 行走速度。
    return Payload;
}

std::vector<std::uint8_t> BuildSpawnPositionPayload(std::int32_t a_X, std::int32_t a_Y, std::int32_t a_Z) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundSpawnPosition);          // 数据包 ID：出生点位置。
    AppendString(Payload, "minecraft:overworld");             // 出生点所属维度。
    AppendUInt64(Payload, PackBlockPosition({a_X, a_Y, a_Z}));  // 出生点位置。
    AppendFloat32(Payload, 0.0F);                             // 出生点角度 Yaw。
    AppendFloat32(Payload, 0.0F);                             // 出生点角度 Pitch。
    return Payload;
}

std::vector<std::uint8_t> BuildPlayerPositionPayload(std::uint32_t a_TeleportId, double a_X, double a_Y, double a_Z) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundPosition);  // 数据包 ID：同步玩家位置。
    AppendVarInt(Payload, a_TeleportId);          // 玩家传送确认 ID。
    AppendFloat64(Payload, a_X);
    AppendFloat64(Payload, a_Y);
    AppendFloat64(Payload, a_Z);
    AppendFloat64(Payload, 0.0);   // X 方向速度增量。
    AppendFloat64(Payload, 0.0);   // Y 方向速度增量。
    AppendFloat64(Payload, 0.0);   // Z 方向速度增量。
    AppendFloat32(Payload, 0.0F);  // 玩家朝向 Yaw。
    AppendFloat32(Payload, 0.0F);  // 玩家朝向 Pitch。
    AppendInt32(Payload, 0);       // 相对坐标标志位；0 表示位置、朝向均使用绝对值。
    return Payload;
}

std::vector<std::uint8_t> BuildStartWaitingForLevelChunksPayload() {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundGameEvent);
    AppendByte(Payload, GameEventStartWaitingForLevelChunks);
    AppendFloat32(Payload, 0.0F);
    return Payload;
}

std::vector<std::uint8_t> BuildViewPositionPayload(std::int32_t a_ChunkX, std::int32_t a_ChunkZ) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundUpdateViewPosition);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_ChunkX));
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_ChunkZ));
    return Payload;
}

std::vector<std::uint8_t> BuildUnloadChunkPayload(std::int32_t a_ChunkX, std::int32_t a_ChunkZ) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundUnloadChunk);
    // 卸载区块包在网络上先写 Z，再写 X。
    AppendInt32(Payload, a_ChunkZ);
    AppendInt32(Payload, a_ChunkX);
    return Payload;
}

std::vector<std::uint8_t> BuildChunkBatchStartPayload() {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundChunkBatchStart);
    return Payload;
}

std::vector<std::uint8_t> BuildChunkBatchFinishedPayload(std::uint32_t a_ChunkCount) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundChunkBatchFinished);
    AppendVarInt(Payload, a_ChunkCount);
    return Payload;
}

std::vector<std::uint8_t> BuildKeepAlivePayload(std::uint64_t a_Id) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundKeepAlive);
    AppendUInt64(Payload, a_Id);
    return Payload;
}

std::vector<std::uint8_t> BuildBlockUpdatePayload(BlockPosition a_Position, BlockType a_Block) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundBlockUpdate);
    AppendUInt64(Payload, PackBlockPosition(a_Position));
    AppendVarInt(Payload, IdsFor(a_Block).StateId);
    return Payload;
}

std::vector<std::uint8_t> BuildBlockChangedAckPayload(std::uint32_t a_Sequence) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundBlockChangedAck);
    AppendVarInt(Payload, a_Sequence);
    return Payload;
}

std::vector<std::uint8_t> BuildInventorySlotPayload(std::size_t a_Slot, BlockType a_Block) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundSetPlayerInventory);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_Slot));  // 玩家背包内的快捷栏编号为 0～8。
    AppendBlockItem(Payload, a_Block);
    return Payload;
}

std::vector<std::uint8_t> BuildSelectedSlotPayload(std::size_t a_Slot) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundSetHeldSlot);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_Slot));
    return Payload;
}

}  // namespace Protocol774
