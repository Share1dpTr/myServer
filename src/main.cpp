// main.cpp

// Implements the command-line entrypoint

#include "Server.h"

#include <charconv>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>

namespace {

/**
 * @brief 传递的字符串是否是一个有效的端口号，并将其转换为 uint16_t 类型。
 * @param a_Text 传递的字符串。
 * @param a_Port 输出参数，用于存储转换后的端口号。
 * @return 如果字符串是有效的端口号，则返回 true，并将转换后的端口号存储在 a_Port 中；否则返回 false。
 */
bool ParsePort(const char* a_Text, std::uint16_t& a_Port) {
    unsigned               Port = 0;
    const std::string_view Text(a_Text);
    const auto             Result = std::from_chars(Text.data(), Text.data() + Text.size(), Port);
    if ((Result.ec != std::errc{}) || (Result.ptr != Text.data() + Text.size()) || (Port == 0) || (Port > 65535)) { return false; }
    a_Port = static_cast<std::uint16_t>(Port);
    return true;
}

}  // namespace

/**
 * @brief 参数使用 [端口号(默认25565)] [快照映射表] [世界存档目录] [压缩阈值，默认 256 字节，-1 禁用]
 *
 */
int main(int a_Argc, char** a_Argv) {
    if (a_Argc > 5) {
        std::cerr << "Usage: " << a_Argv[0] << " [port] [configuration-snapshot] [world-directory] [compression-threshold]\n";
        return 1;
    }

    std::uint16_t Port = 25565;
    if ((a_Argc >= 2) && !ParsePort(a_Argv[1], Port)) {
        std::cerr << "Port must be an integer from 1 to 65535.\n";
        return 1;
    }

    const std::string ConfigurationSnapshot = (a_Argc >= 3) ? a_Argv[2] : "data/registry-774.snapshot";
    const std::string WorldDirectory        = (a_Argc >= 4) ? a_Argv[3] : "data/world";
    PacketFraming     Framing{256};
    if (a_Argc == 5) {
        const std::string_view Text(a_Argv[4]);
        const auto [End, Error] = std::from_chars(Text.data(), Text.data() + Text.size(), Framing.CompressionThreshold);
        if (Error != std::errc{} || End != Text.data() + Text.size() || Framing.CompressionThreshold < -1) {
            std::cerr << "Compression threshold must be -1 (disabled) or a non-negative integer in bytes.\n";
            return 1;
        }
    }
    Server Server(Port, ConfigurationSnapshot, WorldDirectory, Framing);
    return Server.Run();
}
