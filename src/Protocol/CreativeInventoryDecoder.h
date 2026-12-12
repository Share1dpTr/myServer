#pragma once

#include "../Game/CreativeHotbar.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace Protocol774 {

inline constexpr std::uint32_t ServerboundSelectHotbarSlot = 0x34;
inline constexpr std::uint32_t ServerboundSetCreativeSlot  = 0x37;

//! 创造模式快捷栏位(目前只支持快捷栏上的指定物品)
struct CreativeSlotUpdate {
    std::optional<std::size_t> HotbarIndex;  // 物品栏槽位 36～44 对应快捷栏下标 0～8；其他槽位为 std::nullopt。
    HotbarItem                 Item;         // 区分普通方块、空槽和已被其他物品占用的槽位。
};

std::optional<std::size_t>        DecodeCarriedSlot(std::span<const std::uint8_t> a_Payload);
std::optional<CreativeSlotUpdate> DecodeCreativeSlot(std::span<const std::uint8_t> a_Payload);

}  // namespace Protocol774
