#include "Protocol/CreativeInventoryDecoder.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>

namespace {

bool DecodesAs(std::initializer_list<std::uint8_t> a_Payload, HotbarItem a_Expected) {
    const auto Update = Protocol774::DecodeCreativeSlot(a_Payload);
    return Update && Update->HotbarIndex == 2 && Update->Item == a_Expected;
}

}  // namespace

int main() {
    // Window slot 38 is hotbar slot 2. The item ID follows the stack count.
    if (!DecodesAs({0, 38, 64, 27, 0, 0}, HotbarItem::GrassBlock) ||
        !DecodesAs({0, 38, 1, 28, 0, 0}, HotbarItem::Dirt) ||
        !DecodesAs({0, 38, 1, 8, 0, 0}, HotbarItem::Empty) ||
        !DecodesAs({0, 38, 65, 27, 0, 0}, HotbarItem::Empty) ||
        !DecodesAs({0, 38, 1, 27, 0, 1, 1}, HotbarItem::Empty)) {
        std::cerr << "Unexpected creative hotbar item or slot\n";
        return 1;
    }
}
