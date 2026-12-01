#pragma once

#include "../Game/CreativeHotbar.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace Protocol774 {

inline constexpr std::uint32_t ServerboundSetCarriedItem  = 0x34;
inline constexpr std::uint32_t ServerboundSetCreativeSlot = 0x37;

struct CreativeSlotUpdate {
    std::optional<std::size_t> HotbarIndex;  // 普通物品栏、盔甲栏等槽位没有快捷栏下标。
    HotbarItem                 Item;
};

std::optional<std::size_t>        DecodeCarriedSlot(std::span<const std::uint8_t> a_Payload);
std::optional<CreativeSlotUpdate> DecodeCreativeSlot(std::span<const std::uint8_t> a_Payload);

}  // namespace Protocol774
