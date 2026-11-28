#pragma once

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace PacketDecoding {

inline constexpr unsigned MaxVarIntBytes = 5;

// 各读取函数只在成功时更新偏移量和输出。
inline bool ReadVarInt(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset, std::uint32_t& a_Value) {
    std::uint32_t Value  = 0;
    auto          Offset = a_Offset;
    for (unsigned Index = 0; Index < MaxVarIntBytes; ++Index) {
        if (Offset >= a_Input.size()) { return false; }

        const auto Byte = a_Input[Offset++];
        // 32 位 VarInt 的第 5 个字节仅能使用低 4 位。
        if ((Index == MaxVarIntBytes - 1) && ((Byte & 0xf0) != 0)) { return false; }

        Value |= static_cast<std::uint32_t>(Byte & 0x7f) << (Index * 7);
        if ((Byte & 0x80) == 0) {
            a_Offset = Offset;
            a_Value  = Value;
            return true;
        }
    }
    return false;
}

/**
 * @brief 从指定偏移量读取一个大端序无符号整数，最高有效字节在前。
 * @tparam UInt 输出的无符号整数类型，决定要读取的字节数，默认隐式类型等于`a_Value`。
 * @param[in] a_Input 待读取的字节序列。
 * @param[in,out] a_Offset 起始字节下标，成功后前进 sizeof(UInt) 个字节。
 * @param[out] a_Value 成功时写入解码后的整数。
 * @return 读取成功返回 true。偏移量越界或剩余字节不足时返回 false，偏移量和输出值保持原值。
 */
template <std::unsigned_integral UInt>
bool ReadBigEndian(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset, UInt& a_Value) {
    if ((a_Offset > a_Input.size()) || (sizeof(UInt) > a_Input.size() - a_Offset)) { return false; }

    UInt Value = 0;
    // 最高有效字节先读。每次左移 8 位，再将新字节并入低 8 位。
    for (const auto Byte : a_Input.subspan(a_Offset, sizeof(UInt))) { Value = static_cast<UInt>((Value << 8) | Byte); }
    a_Offset += sizeof(UInt);
    a_Value = Value;
    return true;
}

inline bool ReadFloat32(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset, float& a_Value) {
    std::uint32_t Bits = 0;
    if (!ReadBigEndian(a_Input, a_Offset, Bits)) { return false; }
    a_Value = std::bit_cast<float>(Bits);
    return true;
}

inline bool ReadFloat64(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset, double& a_Value) {
    std::uint64_t Bits = 0;
    if (!ReadBigEndian(a_Input, a_Offset, Bits)) { return false; }
    a_Value = std::bit_cast<double>(Bits);
    return true;
}

/**
 * @brief 从指定偏移量读取字符串。先读取 VarInt 长度前缀，再按该长度取得字符串的字节视图。
 * @param[in] a_Input 待读取的字节序列。
 * @param[in,out] a_Offset 长度前缀的起始下标，成功后移动到字符串末尾之后。
 * @param[in] a_MaxBytes 允许的最大字符串长度，以字节为单位。
 * @param[out] a_Value 成功时写入借用输入缓冲区的字符串视图，无需复制字节。
 * @return 读取成功返回 true。长度前缀无效、长度超限或剩余字节不足时返回 false，偏移量和输出视图保持原值。
 * @note 使用视图期间，原始缓冲区必须有效，且对应的字节应保持原样。
 */
inline bool ReadString(std::span<const std::uint8_t> a_Input, std::size_t& a_Offset, std::size_t a_MaxBytes, std::string_view& a_Value) {
    auto          Offset = a_Offset;
    std::uint32_t Length = 0;
    if (!ReadVarInt(a_Input, Offset, Length) || (Length > a_MaxBytes) || (Length > a_Input.size() - Offset)) { return false; }

    a_Value  = std::string_view(reinterpret_cast<const char*>(a_Input.data() + Offset), Length);
    a_Offset = Offset + Length;
    return true;
}

}  // namespace PacketDecoding
