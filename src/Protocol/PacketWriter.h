#pragma once

#include "PacketFraming.h"

#include <cstdint>
#include <span>
#include <vector>

namespace PacketWriter {

/**
 * @brief 将原始数据包封装为符合 Minecraft 协议的完整数据帧。
 *
 * 根据压缩配置决定是否进行 zlib 压缩，并添加相应的
 * Packet Length 和 Data Length 字段。
 *
 * @param a_Payload 包含 Packet ID 和数据内容的原始字节序列。
 * @param a_Framing 数据帧封装配置，默认不启用压缩。
 * @return 封装后的完整数据帧，包体无效或压缩失败时返回空数组。
 * @note 本函数不执行网络 I/O。
 */
std::vector<std::uint8_t> Frame(std::span<const std::uint8_t> a_Payload, PacketFraming a_Framing = {});

// @brief 将载荷
bool Send(int a_Socket, std::span<const std::uint8_t> a_Payload, PacketFraming a_Framing = {});
}  // namespace PacketWriter
