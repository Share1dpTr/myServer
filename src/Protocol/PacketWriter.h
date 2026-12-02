#pragma once

#include <cstdint>
#include <span>

namespace PacketWriter {
// 载荷包含包 ID；添加 VarInt 长度前缀并写完整帧。
bool Send(int a_Socket, std::span<const std::uint8_t> a_Payload);
}  // namespace PacketWriter
