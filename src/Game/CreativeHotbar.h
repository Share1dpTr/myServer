#pragma once

#include "../World/BlockType.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// 快捷栏跟踪普通方块物品。Air 表示空手或未跟踪的物品。
struct HotbarItem {
    static constexpr std::uint32_t MaxCount = 64;

    BlockType     Block     = BlockType::Air;
    bool          Untracked = false;  // !已被其他物品占用，选取方块时不能当成空槽。(目前只处理方块，其它物品会当成true)
    std::uint32_t Count     = Block == BlockType::Air ? 0 : 1;

    bool operator==(const HotbarItem&) const = default;
};

struct CreativeHotbar {
    static constexpr std::size_t SlotCount = 9;

    std::array<HotbarItem, SlotCount> Items{};
    std::size_t                       SelectedSlot = 0;

    [[nodiscard]] HotbarItem MainHand() const {
        const auto& Item = Items[SelectedSlot];
        return Item.Untracked ? HotbarItem{} : Item;
    }

    // TODO: 目前捡起物品只插入快捷栏,不检查背包
    std::uint32_t Insert(HotbarItem a_Stack) {
        for (auto& Slot : Items) {
            if (Slot.Block != a_Stack.Block) { continue; }
            const auto Transfer = std::min(a_Stack.Count, HotbarItem::MaxCount - Slot.Count);
            Slot.Count += Transfer;
            a_Stack.Count -= Transfer;
            if (!a_Stack.Count) { return 0; }
        }
        for (auto& Slot : Items) {
            if (Slot == HotbarItem{}) {
                Slot = a_Stack;  // 每个掉落物本身不超过单组上限。
                return 0;
            }
        }
        return a_Stack.Count;
    }

    /** 创造模式中键选取方块时，应该选中哪个快捷栏槽位 */
    [[nodiscard]] std::size_t SlotForPick(HotbarItem a_Item) const {
        std::optional<std::size_t> EmptySlot;
        for (std::size_t Offset = 0; Offset < SlotCount; ++Offset) {
            const auto Slot = (SelectedSlot + Offset) % SlotCount;
            if (Items[Slot].Block == a_Item.Block) { return Slot; }               // 优先选中已有的方块
            if (!EmptySlot && Items[Slot] == HotbarItem{}) { EmptySlot = Slot; }  // 没有同种方块，但有空槽
        }
        return EmptySlot.value_or(SelectedSlot);
    }
};
