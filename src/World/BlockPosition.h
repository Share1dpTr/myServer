#pragma once

#include <cstdint>

/** @brief 世界中的整数方块坐标，以方块为单位。 */
struct BlockPosition {
    std::int32_t X;
    std::int32_t Y;
    std::int32_t Z;
};
