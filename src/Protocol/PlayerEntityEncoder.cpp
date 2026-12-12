#include "PlayerEntityEncoder.h"

#include "BlockItemEncoding.h"
#include "PacketEncoding.h"

#include <cmath>

namespace {

using PacketEncoding::AppendByte;
using PacketEncoding::AppendFloat32;
using PacketEncoding::AppendFloat64;
using PacketEncoding::AppendString;
using PacketEncoding::AppendVarInt;

constexpr std::uint32_t ClientboundAddEntity          = 0x01;
constexpr std::uint32_t ClientboundEntityPositionSync = 0x23;
constexpr std::uint32_t ClientboundPlayerInfoRemove   = 0x43;
constexpr std::uint32_t ClientboundPlayerInfoUpdate   = 0x44;
constexpr std::uint32_t ClientboundRemoveEntities     = 0x4b;
constexpr std::uint32_t ClientboundRotateHead         = 0x51;
constexpr std::uint32_t ClientboundSetEquipment       = 0x64;
constexpr std::uint32_t PlayerEntityType              = 155;
constexpr std::uint8_t  AddPlayerAction               = 0x01;

std::uint8_t EncodeAngle(float a_Degrees) {
    return static_cast<std::uint8_t>(static_cast<int>(std::floor(std::fmod(a_Degrees, 360.0) * (256.0 / 360.0))));
}

std::vector<std::uint8_t> BuildSpawnEntity(std::int32_t a_EntityId, const PlayerUuid& a_Uuid, std::uint32_t a_Type, const PlayerPose& Pose) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundAddEntity);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_EntityId));
    Payload.insert(Payload.end(), a_Uuid.begin(), a_Uuid.end());
    AppendVarInt(Payload, a_Type);
    AppendFloat64(Payload, Pose.X);
    AppendFloat64(Payload, Pose.Y);
    AppendFloat64(Payload, Pose.Z);
    AppendByte(Payload, 0);  // 全零的压缩速度向量只占一个字节。
    AppendByte(Payload, EncodeAngle(Pose.Pitch));
    AppendByte(Payload, EncodeAngle(Pose.Yaw));
    AppendByte(Payload, EncodeAngle(Pose.Yaw));  // 头部朝向。
    AppendVarInt(Payload, 0);
    return Payload;
}

}  // namespace

namespace Protocol774 {

std::vector<std::uint8_t> BuildPlayerInfoPayload(const PlayerProfile& a_Profile) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundPlayerInfoUpdate);
    AppendByte(Payload, AddPlayerAction);
    AppendVarInt(Payload, 1);
    Payload.insert(Payload.end(), a_Profile.Uuid.begin(), a_Profile.Uuid.end());
    AppendString(Payload, a_Profile.Username);
    AppendVarInt(Payload, 0);  // 离线资料没有签名属性，客户端使用默认外观。
    return Payload;
}

std::vector<std::uint8_t> BuildRemovePlayerInfoPayload(const PlayerUuid& a_Uuid) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundPlayerInfoRemove);
    AppendVarInt(Payload, 1);
    Payload.insert(Payload.end(), a_Uuid.begin(), a_Uuid.end());
    return Payload;
}

std::vector<std::uint8_t> BuildSpawnPlayerPayload(std::int32_t a_EntityId, const PlayerSnapshot& a_Player) {
    return BuildSpawnEntity(a_EntityId, a_Player.Profile.Uuid, PlayerEntityType, a_Player.Pose);
}

std::vector<std::uint8_t> BuildSpawnDropPayload(std::int32_t a_EntityId, const DroppedItem& a_Drop) {
    constexpr std::uint32_t ItemEntityType = 71;
    return BuildSpawnEntity(a_EntityId, a_Drop.Uuid, ItemEntityType, a_Drop.Pose);
}

std::vector<std::uint8_t> BuildDropMetadata(std::int32_t a_EntityId, HotbarItem a_Item) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, 0x61);  // Set Entity Data (protocol 774).
    AppendVarInt(Payload, a_EntityId);
    AppendByte(Payload, 8);    // Item entity's stack field.
    AppendVarInt(Payload, 7);  // ItemStack serializer.
    AppendBlockItem(Payload, a_Item);
    AppendByte(Payload, 0xff);
    return Payload;
}

std::vector<std::uint8_t> BuildMainHandEquipmentPayload(std::int32_t a_EntityId, HotbarItem a_Item) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundSetEquipment);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_EntityId));
    AppendByte(Payload, 0);  // 主手槽位 0

    AppendBlockItem(Payload, a_Item);
    return Payload;
}

std::vector<std::uint8_t> BuildPlayerMovementPayload(std::int32_t a_EntityId, const PlayerPose& a_Pose) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundEntityPositionSync);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_EntityId));
    AppendFloat64(Payload, a_Pose.X);
    AppendFloat64(Payload, a_Pose.Y);
    AppendFloat64(Payload, a_Pose.Z);
    AppendFloat64(Payload, 0.0);
    AppendFloat64(Payload, 0.0);
    AppendFloat64(Payload, 0.0);
    AppendFloat32(Payload, a_Pose.Yaw);
    AppendFloat32(Payload, a_Pose.Pitch);
    AppendByte(Payload, a_Pose.OnGround);
    return Payload;
}

std::vector<std::uint8_t> BuildPlayerHeadYawPayload(std::int32_t a_EntityId, float a_Yaw) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundRotateHead);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_EntityId));
    AppendByte(Payload, EncodeAngle(a_Yaw));
    return Payload;
}

std::vector<std::uint8_t> BuildRemoveEntityPayload(std::int32_t a_EntityId) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundRemoveEntities);
    AppendVarInt(Payload, 1);
    AppendVarInt(Payload, static_cast<std::uint32_t>(a_EntityId));
    return Payload;
}

}  // namespace Protocol774
