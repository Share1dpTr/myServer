#include "CreativeInventoryDecoder.h"

#include "PacketDecoding.h"

#include <limits>

namespace {

using PacketDecoding::ReadBigEndian;
using PacketDecoding::ReadVarInt;

constexpr std::uint16_t FirstHotbarSlot  = 36;  // 玩家物品栏窗口中的快捷栏起点。
constexpr std::uint32_t GrassBlockItemId = 27;
constexpr std::uint32_t DirtItemId       = 28;
constexpr std::uint32_t BlockStackLimit  = 64;

bool ReadNonnegativeVarInt(std::span<const std::uint8_t> a_Payload, std::size_t& a_Offset, std::uint32_t& a_Value) {
    return ReadVarInt(a_Payload, a_Offset, a_Value) && (a_Value <= std::numeric_limits<std::int32_t>::max());
}

std::optional<HotbarItem> ReadCreativeItem(std::span<const std::uint8_t> a_Payload, std::size_t a_Offset) {
    std::uint32_t Count = 0;
    if (!ReadNonnegativeVarInt(a_Payload, a_Offset, Count)) { return std::nullopt; }
    if (Count == 0) {
        if (a_Offset != a_Payload.size()) { return std::nullopt; }
        return HotbarItem::Empty;
    }

    std::uint32_t ItemId  = 0;
    std::uint32_t Added   = 0;
    std::uint32_t Removed = 0;
    if (!ReadNonnegativeVarInt(a_Payload, a_Offset, ItemId) || !ReadNonnegativeVarInt(a_Payload, a_Offset, Added) ||
        !ReadNonnegativeVarInt(a_Payload, a_Offset, Removed)) {
        return std::nullopt;
    }

    // 创造模式包的新增组件各有长度前缀，无需解码组件内容即可跳过。
    for (std::uint32_t Index = 0; Index < Added; ++Index) {
        std::uint32_t ComponentId = 0;
        std::uint32_t Length      = 0;
        if (!ReadNonnegativeVarInt(a_Payload, a_Offset, ComponentId) || !ReadNonnegativeVarInt(a_Payload, a_Offset, Length) ||
            (Length > a_Payload.size() - a_Offset)) {
            return std::nullopt;
        }
        a_Offset += Length;
    }
    for (std::uint32_t Index = 0; Index < Removed; ++Index) {
        std::uint32_t ComponentId = 0;
        if (!ReadNonnegativeVarInt(a_Payload, a_Offset, ComponentId)) { return std::nullopt; }
    }
    if (a_Offset != a_Payload.size()) { return std::nullopt; }

    if ((Count > BlockStackLimit) || (Added != 0) || (Removed != 0)) { return HotbarItem::Empty; }
    switch (ItemId) {
        case GrassBlockItemId: return HotbarItem::GrassBlock;
        case DirtItemId: return HotbarItem::Dirt;
        default: return HotbarItem::Empty;
    }
}

}  // namespace

namespace Protocol774 {

std::optional<std::size_t> DecodeCarriedSlot(std::span<const std::uint8_t> a_Payload) {
    std::size_t   Offset = 0;
    std::uint16_t Slot   = 0;
    if (!ReadBigEndian(a_Payload, Offset, Slot) || (Offset != a_Payload.size()) || (Slot >= CreativeHotbar::SlotCount)) { return std::nullopt; }
    return Slot;
}

std::optional<CreativeSlotUpdate> DecodeCreativeSlot(std::span<const std::uint8_t> a_Payload) {
    std::size_t   Offset = 0;
    std::uint16_t Slot   = 0;
    if (!ReadBigEndian(a_Payload, Offset, Slot)) { return std::nullopt; }

    const auto Item = ReadCreativeItem(a_Payload, Offset);
    if (!Item) { return std::nullopt; }

    std::optional<std::size_t> HotbarIndex;
    if ((Slot >= FirstHotbarSlot) && (Slot < FirstHotbarSlot + CreativeHotbar::SlotCount)) { HotbarIndex = Slot - FirstHotbarSlot; }
    return CreativeSlotUpdate{HotbarIndex, *Item};
}

}  // namespace Protocol774
