#include "PlayerActionDecoder.h"

#include "BlockPositionCodec.h"
#include "PacketDecoding.h"

#include <cmath>
#include <cstddef>
#include <limits>

namespace Protocol774 {

std::optional<BlockPosition> DecodePickItemFromBlock(std::span<const std::uint8_t> a_Payload) {
    std::size_t Offset = 0;
    std::uint64_t Position = 0;
    std::uint8_t IncludeData = 0;  // 普通方块没有额外的方块实体数据。
    if (!PacketDecoding::ReadBigEndian(a_Payload, Offset, Position) || !PacketDecoding::ReadBigEndian(a_Payload, Offset, IncludeData) ||
        IncludeData > 1 || Offset != a_Payload.size()) { return std::nullopt; }
    return UnpackBlockPosition(Position);
}

std::optional<PlayerAction> DecodePlayerAction(std::span<const std::uint8_t> a_Payload) {
    std::size_t   Offset         = 0;
    std::uint32_t Action         = 0;
    std::uint64_t PackedPosition = 0;
    std::uint8_t  Face           = 0;
    std::uint32_t Sequence       = 0;

    if (!PacketDecoding::ReadVarInt(a_Payload, Offset, Action) || (Action > static_cast<std::uint32_t>(PlayerActionType::Stab)) ||
        !PacketDecoding::ReadBigEndian(a_Payload, Offset, PackedPosition) || !PacketDecoding::ReadBigEndian(a_Payload, Offset, Face) ||
        !PacketDecoding::ReadVarInt(a_Payload, Offset, Sequence) || (Sequence > std::numeric_limits<std::int32_t>::max()) ||
        (Offset != a_Payload.size())) {
        return std::nullopt;
    }

    // 只有破坏动作使用方块面，取值为 0～5。
    const auto Type = static_cast<PlayerActionType>(Action);
    if ((Type <= PlayerActionType::StopDestroyBlock) && (Face > static_cast<std::uint8_t>(BlockFace::East))) { return std::nullopt; }

    return PlayerAction{Type, UnpackBlockPosition(PackedPosition), Sequence};
}

std::optional<UseItemOn> DecodeUseItemOn(std::span<const std::uint8_t> a_Payload) {
    using namespace PacketDecoding;

    std::size_t Offset = 0;
    std::uint32_t Hand = 0;
    std::uint64_t PackedPosition = 0;
    std::uint32_t Face = 0;
    if (!ReadVarInt(a_Payload, Offset, Hand) || (Hand > 1) || !ReadBigEndian(a_Payload, Offset, PackedPosition) ||
        !ReadVarInt(a_Payload, Offset, Face) || (Face > static_cast<std::uint32_t>(BlockFace::East))) {
        return std::nullopt;
    }

    // 光标的三个坐标用于描述命中点。普通方块的落点只依赖被点击的方块面。
    for (int Axis = 0; Axis < 3; ++Axis) {
        float Cursor = 0.0F;
        if (!ReadFloat32(a_Payload, Offset, Cursor) || !std::isfinite(Cursor)) { return std::nullopt; }
    }

    std::uint8_t InsideBlock = 0;
    std::uint8_t WorldBorderHit = 0;
    std::uint32_t Sequence = 0;
    if (!ReadBigEndian(a_Payload, Offset, InsideBlock) || (InsideBlock > 1) ||
        !ReadBigEndian(a_Payload, Offset, WorldBorderHit) || (WorldBorderHit > 1) ||
        !ReadVarInt(a_Payload, Offset, Sequence) || (Sequence > std::numeric_limits<std::int32_t>::max()) ||
        (Offset != a_Payload.size())) {
        return std::nullopt;
    }

    return UseItemOn{UnpackBlockPosition(PackedPosition), static_cast<BlockFace>(Face), Sequence, Hand == 1, WorldBorderHit == 1};
}

}  // namespace Protocol774
