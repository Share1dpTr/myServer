#pragma once

#include "../World/BlockType.h"

#include <array>
#include <cstddef>
#include <optional>

// 快捷栏跟踪普通方块物品。Air 表示空手或未跟踪的物品。
struct HotbarItem {
    BlockType Block                               = BlockType::Air;
    bool      Untracked                           = false;  // !已被其他物品占用，选取方块时不能当成空槽。(目前只处理方块，其它物品会当成true)
    bool      operator==(const HotbarItem&) const = default;
};

struct CreativeHotbar {
    static constexpr std::size_t SlotCount = 9;

    std::array<HotbarItem, SlotCount> Items{};
    std::size_t                       SelectedSlot = 0;

    [[nodiscard]] HotbarItem MainHand() const { return {Items[SelectedSlot].Block}; }

    /** 创造模式中键选取方块时，应该选中哪个快捷栏槽位 */
    [[nodiscard]] std::size_t SlotForPick(HotbarItem a_Item) const {
        std::optional<std::size_t> EmptySlot;
        for (std::size_t Offset = 0; Offset < SlotCount; ++Offset) {
            const auto Slot = (SelectedSlot + Offset) % SlotCount;
            if (Items[Slot] == a_Item) { return Slot; }                           // 优先选中已有的方块
            if (!EmptySlot && Items[Slot] == HotbarItem{}) { EmptySlot = Slot; }  // 没有同种方块，但有空槽
        }
        return EmptySlot.value_or(SelectedSlot);
    }
};
