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
    const HotbarItem Untracked{BlockType::Air, true};
    if (!DecodesAs({0, 38, 64, 27, 0, 0}, {BlockType::GrassBlock, false, 64}) ||
        !DecodesAs({0, 38, 1, 28, 0, 0}, {BlockType::Dirt}) ||
        !DecodesAs({0, 38, 1, 36, 0, 0}, {BlockType::OakPlanks}) ||
        !DecodesAs({0, 38, 1, 0xf4, 0x04, 0, 0}, {BlockType::RedConcrete}) ||
        !DecodesAs({0, 38, 0}, {}) ||
        !DecodesAs({0, 38, 1, 8, 0, 0}, Untracked) ||
        !DecodesAs({0, 38, 65, 27, 0, 0}, Untracked) ||
        !DecodesAs({0, 38, 1, 27, 0, 1, 1}, Untracked)) {
        std::cerr << "Unexpected creative hotbar item or slot\n";
        return 1;
    }
}
