#pragma once

#include "../Game/CreativeHotbar.h"
#include "BlockRegistry.h"
#include "PacketEncoding.h"

namespace Protocol774 {
// 主手展示及创造选取均发送实际堆叠数量，不附加自定义组件。
inline void AppendBlockItem(std::vector<std::uint8_t>& a_Payload, HotbarItem a_Item) {
    if (a_Item.Block == BlockType::Air) {
        PacketEncoding::AppendVarInt(a_Payload, 0);
        return;
    }
    PacketEncoding::AppendVarInt(a_Payload, a_Item.Count);
    PacketEncoding::AppendVarInt(a_Payload, IdsFor(a_Item.Block).ItemId);
    PacketEncoding::AppendVarInt(a_Payload, 0);
    PacketEncoding::AppendVarInt(a_Payload, 0);
}
}  // namespace Protocol774
