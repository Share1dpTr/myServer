#pragma once

#include <bit>
#include <cstdint>
#include <string_view>
#include <vector>

namespace PacketEncoding {

constexpr std::uint32_t VarIntSize(std::uint32_t a_Value) {
    std::uint32_t Size = 1;
    while (a_Value >= 128) {
        a_Value >>= 7;
        ++Size;
    }
    return Size;
}

inline void AppendVarInt(std::vector<std::uint8_t>& a_Output, std::uint32_t a_Value) {
    do {
        auto Byte = static_cast<std::uint8_t>(a_Value & 0x7f);
        a_Value >>= 7;
        if (a_Value != 0) { Byte |= 0x80; }
        a_Output.push_back(Byte);
    } while (a_Value != 0);
}

inline void AppendByte(std::vector<std::uint8_t>& a_Output, std::uint8_t a_Value) {
    a_Output.push_back(a_Value);
}

inline void AppendUInt16(std::vector<std::uint8_t>& a_Output, std::uint16_t a_Value) {
    a_Output.push_back(static_cast<std::uint8_t>(a_Value >> 8));
    a_Output.push_back(static_cast<std::uint8_t>(a_Value));
}

inline void AppendUInt32(std::vector<std::uint8_t>& a_Output, std::uint32_t a_Value) {
    for (int Shift = 24; Shift >= 0; Shift -= 8) { a_Output.push_back(static_cast<std::uint8_t>(a_Value >> Shift)); }
}

inline void AppendInt32(std::vector<std::uint8_t>& a_Output, std::int32_t a_Value) {
    AppendUInt32(a_Output, static_cast<std::uint32_t>(a_Value));
}

inline void AppendUInt64(std::vector<std::uint8_t>& a_Output, std::uint64_t a_Value) {
    for (int Shift = 56; Shift >= 0; Shift -= 8) { a_Output.push_back(static_cast<std::uint8_t>(a_Value >> Shift)); }
}

inline void AppendInt64(std::vector<std::uint8_t>& a_Output, std::int64_t a_Value) {
    AppendUInt64(a_Output, static_cast<std::uint64_t>(a_Value));
}

inline void AppendFloat32(std::vector<std::uint8_t>& a_Output, float a_Value) {
    AppendUInt32(a_Output, std::bit_cast<std::uint32_t>(a_Value));
}

inline void AppendFloat64(std::vector<std::uint8_t>& a_Output, double a_Value) {
    AppendUInt64(a_Output, std::bit_cast<std::uint64_t>(a_Value));
}

inline void AppendString(std::vector<std::uint8_t>& a_Output, std::string_view a_Value) {
    AppendVarInt(a_Output, static_cast<std::uint32_t>(a_Value.size()));
    a_Output.insert(a_Output.end(), a_Value.begin(), a_Value.end());
}

}  // namespace PacketEncoding
