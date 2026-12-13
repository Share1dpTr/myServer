#pragma once

#include <cstddef>
#include <cstdint>

// 第一个字节     第二个字节     第三个字节
// 1xxxxxxx      1xxxxxxx      0xxxxxxx
//  └─7 bit─┘     └─7 bit─┘     └─7 bit─┘
//
// 未压缩
//[ 包长度 VarInt ][ 包ID VarInt ][ 载荷 Payload ]
//
// 压缩后
//[ 包长度 VarInt ][ 数据长度 VarInt ][ 载荷 + 包ID  Payload ]

/**
 * @brief 包结构
 *
 * @param CompressionThreshold 压缩阈值，它决定一个数据包达到多大时，才需要使用 zlib 压缩
 */
struct PacketFraming {
    static constexpr std::uint32_t MaxPacketSize  = 1024 * 1024;  // 服务端对解压后包体的限制
    static constexpr std::size_t   MaxLengthBytes = 3;            // 数据包长度字段（Packet Length）最多占用的字节数

    std::int32_t CompressionThreshold = -1;  // 压缩阈值，它决定一个数据包达到多大时，才需要使用 zlib 压缩。

    [[nodiscard]] bool CompressionEnabled() const { return CompressionThreshold >= 0; }  // 是否启用压缩协议
    [[nodiscard]] bool ShouldCompress(std::size_t a_Size) const {                        // 是否达到压缩阈值
        return CompressionEnabled() && a_Size >= static_cast<std::size_t>(CompressionThreshold);
    }
};
