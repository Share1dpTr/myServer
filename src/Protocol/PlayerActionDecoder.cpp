#include "PlayerActionDecoder.h"

#include "BlockPositionCodec.h"
#include "PacketDecoding.h"

#include <cstddef>
#include <limits>

namespace Protocol774 {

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
    if ((Type <= PlayerActionType::StopDestroyBlock) && (Face > 5)) { return std::nullopt; }

    return PlayerAction{Type, UnpackBlockPosition(PackedPosition), Sequence};
}

}  // namespace Protocol774
