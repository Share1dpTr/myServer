#pragma once

#include "BlockRegistry.h"
#include "PacketEncoding.h"

namespace Protocol774 {
// 主手展示及创造选取均发送一件无自定义组件的普通方块。
inline void AppendBlockItem(std::vector<std::uint8_t>& a_Payload, BlockType a_Block) {
    if (a_Block == BlockType::Air) {
        PacketEncoding::AppendVarInt(a_Payload, 0);
        return;
    }
    PacketEncoding::AppendVarInt(a_Payload, 1);
    PacketEncoding::AppendVarInt(a_Payload, IdsFor(a_Block).ItemId);
    PacketEncoding::AppendVarInt(a_Payload, 0);
    PacketEncoding::AppendVarInt(a_Payload, 0);
}
}  // namespace Protocol774
