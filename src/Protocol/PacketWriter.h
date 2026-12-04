#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace PacketWriter {
std::vector<std::uint8_t> Frame(std::span<const std::uint8_t> a_Payload);

// 载荷包含包 ID；添加 VarInt 长度前缀并写完整帧。
bool Send(int a_Socket, std::span<const std::uint8_t> a_Payload);
}  // namespace PacketWriter
