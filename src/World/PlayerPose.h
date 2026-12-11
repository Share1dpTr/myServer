#pragma once

#include <cmath>

struct PlayerPose {
    double X = 0.0;
    double Y = 0.0;
    double Z = 0.0;
    float Yaw = 0.0F;
    float Pitch = 0.0F;

    // 这是客户端报告的状态，供会话记录。
    bool OnGround = false;
    bool HorizontalCollision = false;

    [[nodiscard]] bool HasValidPosition() const {
        constexpr double MaxHorizontalPosition = 30'000'000.0;
        return std::abs(X) <= MaxHorizontalPosition && std::isfinite(Y) && std::abs(Z) <= MaxHorizontalPosition;
    }

    bool operator==(const PlayerPose&) const = default;
};
