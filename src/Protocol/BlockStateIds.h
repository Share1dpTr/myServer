#pragma once

#include <array>
#include <cstdint>

namespace Protocol774 {

// 按 BlockType 的枚举顺序排列，供区块调色板和单方块更新共用。
inline constexpr std::array<std::uint32_t, 3> BlockStateIds{0 /*空气*/, 8 /*草方块*/, 10 /*泥土*/};

}  // namespace Protocol774
