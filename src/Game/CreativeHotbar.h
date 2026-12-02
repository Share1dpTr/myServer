#pragma once

#include <array>
#include <cstddef>

enum class HotbarItem {
    Empty,
    Dirt,
    GrassBlock,
};

struct CreativeHotbar {
    static constexpr std::size_t SlotCount = 9;

    std::array<HotbarItem, SlotCount> Items{};
    std::size_t SelectedSlot = 0;

    [[nodiscard]] HotbarItem MainHand() const { return Items[SelectedSlot]; }
};
