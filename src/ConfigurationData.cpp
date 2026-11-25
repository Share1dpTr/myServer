// ConfigurationData.cpp

// Implements loading and validation of the protocol configuration snapshot

#include "ConfigurationData.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <fstream>
#include <set>
#include <utility>

namespace {

constexpr std::uint32_t ProtocolVersion         = 774;
constexpr std::uint16_t SnapshotFormatVersion   = 1;
constexpr std::size_t   SnapshotHeaderSize      = 14;
constexpr std::size_t   MaximumSnapshotSize     = 64 * 1024 * 1024;
constexpr std::uint32_t MaximumPacketCount      = 4096;
constexpr std::uint32_t MaximumPacketSize       = 1024 * 1024;
constexpr std::uint32_t ServerboundKnownPacksId = 0x07;
constexpr std::uint32_t ClientboundFeatureFlags = 0x0c;
constexpr std::uint32_t ClientboundTags         = 0x0d;
constexpr std::uint32_t ClientboundKnownPacksId = 0x0e;
constexpr std::uint32_t ClientboundRegistryData = 0x07;
constexpr std::uint32_t ClientboundFinishConfig = 0x03;

bool ReadVarInt(const std::vector<std::uint8_t>& a_Input, std::size_t& a_Offset, std::uint32_t& a_Value) {
    a_Value = 0;
    for (unsigned Index = 0; Index < 5; ++Index) {
        if (a_Offset >= a_Input.size()) { return false; }

        const auto Byte = a_Input[a_Offset++];
        if ((Index == 4) && ((Byte & 0xf0) != 0)) { return false; }

        a_Value |= static_cast<std::uint32_t>(Byte & 0x7f) << (Index * 7);
        if ((Byte & 0x80) == 0) { return true; }
    }
    return false;
}

bool ReadString(const std::vector<std::uint8_t>& a_Input, std::size_t& a_Offset, std::string& a_Value) {
    std::uint32_t Length = 0;
    if (!ReadVarInt(a_Input, a_Offset, Length) || (Length > 32767) || (Length > a_Input.size() - a_Offset)) { return false; }

    a_Value.assign(reinterpret_cast<const char*>(a_Input.data() + a_Offset), Length);
    a_Offset += Length;
    return true;
}

bool ReadPacketId(const std::vector<std::uint8_t>& a_Packet, std::uint32_t& a_PacketId, std::size_t& a_Offset) {
    a_Offset = 0;
    return ReadVarInt(a_Packet, a_Offset, a_PacketId);
}

/**
 * @brief 从字节数据中读取一个 16 位大端序整数，例如字节 0b00010010、0b00110100 组合为 0b00010010 00110100。
 * @param a_Data 输入字节数据。
 * @param a_Offset 读取偏移量；成功读取后前进 2 字节。
 * @param a_Value 输出读取到的整数。
 * @return 数据中剩余字节足够时返回 true，否则返回 false。

 */
bool ReadBigEndian16(const std::vector<std::uint8_t>& a_Data, std::size_t& a_Offset, std::uint16_t& a_Value) {
    if (a_Offset + 2 > a_Data.size()) { return false; }
    a_Value = (static_cast<std::uint16_t>(a_Data[a_Offset]) << 8) | a_Data[a_Offset + 1];
    a_Offset += 2;
    return true;
}

/**
 * @brief 从字节数据中读取一个 32 位大端序整数。
 * @param a_Data 输入字节数据。
 * @param a_Offset 读取偏移量；成功读取后前进 4 字节。
 * @param a_Value 输出读取到的整数。
 * @return 数据中剩余字节足够时返回 true，否则返回 false。

 */
bool ReadBigEndian32(const std::vector<std::uint8_t>& a_Data, std::size_t& a_Offset, std::uint32_t& a_Value) {
    if (a_Offset + 4 > a_Data.size()) { return false; }
    a_Value = (static_cast<std::uint32_t>(a_Data[a_Offset]) << 24) | (static_cast<std::uint32_t>(a_Data[a_Offset + 1]) << 16) |
              (static_cast<std::uint32_t>(a_Data[a_Offset + 2]) << 8) | static_cast<std::uint32_t>(a_Data[a_Offset + 3]);
    a_Offset += 4;
    return true;
}

/**
 * @brief 校验 Configuration 阶段的 Feature Flags 数据包。
 *
 * 数据包必须以 Feature Flags 包 ID 开头，随后包含特性数量。
 * 函数逐个读取特性名称，并要求整个载荷被完全解析且存在 vanilla 特性。
 *
 * @param a_Packet 待校验的 Feature Flags 数据包载荷。
 * @return 数据包格式有效且包含 minecraft:vanilla 特性时返回 true，否则返回 false。
 *
 */
bool ParseFeatureFlags(const std::vector<std::uint8_t>& a_Packet) {
    std::size_t   Offset   = 0;
    std::uint32_t PacketId = 0;  // 包 ID
    std::uint32_t Count    = 0;  // 特性数量

    // 读取包 ID 和特性数量，并限制数量范围以防异常输入。
    if (!ReadPacketId(a_Packet, PacketId, Offset) || (PacketId != ClientboundFeatureFlags) || !ReadVarInt(a_Packet, Offset, Count) || (Count > 256)) {
        return false;
    }

    bool HasVanillaFeature = false;

    // 逐个读取特性名称，并记录是否包含服务器要求的 vanilla 特性。
    for (std::uint32_t Index = 0; Index < Count; ++Index) {
        std::string Feature;
        if (!ReadString(a_Packet, Offset, Feature)) { return false; }
        HasVanillaFeature |= (Feature == "minecraft:vanilla");
    }

    // vanilla 特性必须存在，并且载荷中不能有未解析的尾随数据。
    return HasVanillaFeature && (Offset == a_Packet.size());
}

/**
 * @brief 校验并解析 Select Known Packs 数据包中的资源包列表。
 * @param a_Packet 待校验的 Select Known Packs 数据包载荷。
 * @param a_KnownPacks 输出参数；解析成功时保存资源包命名空间、名称和版本。
 * @return 包 ID、数量、字符串和载荷长度均有效时返回 true，否则返回 false。
 *
 * 每个资源包由 namespace、name、version 三个字符串组成，例如
 * namespace="minecraft"，name="vanilla"，version="1.21.11"。
 * 解析只在整个载荷校验成功后才更新输出参数，避免残留部分结果。
 */
bool ParseKnownPacks(const std::vector<std::uint8_t>& a_Packet, std::vector<ConfigurationData::KnownPack>& a_KnownPacks) {
    std::size_t   Offset   = 0;
    std::uint32_t PacketId = 0;
    std::uint32_t Count    = 0;

    // 读取包 ID 和资源包数量，并限制数量防止异常的大型载荷。
    if (!ReadPacketId(a_Packet, PacketId, Offset) || (PacketId != ClientboundKnownPacksId) || !ReadVarInt(a_Packet, Offset, Count) || (Count > 256)) {
        return false;
    }

    std::vector<ConfigurationData::KnownPack> ParsedPacks;
    ParsedPacks.reserve(Count);

    // 每个资源包依次读取命名空间、名称和版本三个字符串 ex {"minecraft" ,"vanilla" ,"1.21.11"}
    for (std::uint32_t Index = 0; Index < Count; ++Index) {
        ConfigurationData::KnownPack Pack;
        if (!ReadString(a_Packet, Offset, Pack.Namespace) || !ReadString(a_Packet, Offset, Pack.Name) ||
            !ReadString(a_Packet, Offset, Pack.Version)) {
            return false;
        }
        ParsedPacks.push_back(std::move(Pack));
    }

    // 所有字节都必须属于资源包列表，不能留下未解析的尾随数据。
    if (Offset != a_Packet.size()) { return false; }

    // 只有完整解析成功才提交结果。
    a_KnownPacks = std::move(ParsedPacks);
    return true;
}

/**
 * @brief 校验并读取 Registry Data 数据包的包头信息。
 * @param a_Packet 待校验的 Registry Data 数据包载荷。
 * @param a_RegistryName 输出参数 {"minecraft: ...."} ；成功读取注册表名称后保存到此处。
 * @return 注册表名称、包 ID、条目数量和剩余载荷均有效时返回 true，否则返回 false。
 *
 * 此函数只解析包头，不解析具体注册表条目。
 * 注册表名称必须以 minecraft: 开头，并且至少包含一个条目；
 * 后续仍必须至少存在条目数据，因此偏移量不能到达载荷末尾。
 */
bool ParseRegistryHeader(const std::vector<std::uint8_t>& a_Packet, std::string& a_RegistryName) {
    std::size_t   Offset     = 0;
    std::uint32_t PacketId   = 0;
    std::uint32_t EntryCount = 0;

    // 读取包 ID、注册表名称和条目数量。
    if (!ReadPacketId(a_Packet, PacketId, Offset) || (PacketId != ClientboundRegistryData) || !ReadString(a_Packet, Offset, a_RegistryName) ||
        !ReadVarInt(a_Packet, Offset, EntryCount)) {
        return false;
    }

    // 此处只校验包头；具体条目由快照提取和外部配置内容负责提供。
    return a_RegistryName.starts_with("minecraft:") && (EntryCount > 0) && (Offset < a_Packet.size());
}

/**
 * @brief 校验客户端选择的已知资源包是否来自服务器提供的列表。
 * @param a_Packet 客户端发送的 Select Known Packs 响应载荷。
 * @param a_OfferedPacks 服务器先前提供给客户端的资源包列表。
 * @return 响应格式有效且所有选择都属于服务器提供的资源包时返回 true，否则返回 false。
 *
 * 函数按包中的顺序读取每个资源包，并要求选择数量不超过服务器提供的数量。
 * 重复或未提供的资源包会被拒绝；完全消费载荷后再进行顺序匹配。
 */
bool ParseKnownPacksResponse(const std::vector<std::uint8_t>& a_Packet, const std::vector<ConfigurationData::KnownPack>& a_OfferedPacks) {
    std::size_t   Offset   = 0;
    std::uint32_t PacketId = 0;
    std::uint32_t Count    = 0;

    // 读取包 ID 和选择数量，并确保数量不会超过服务器提供的资源包数。
    if (!ReadPacketId(a_Packet, PacketId, Offset) || (PacketId != ServerboundKnownPacksId) || !ReadVarInt(a_Packet, Offset, Count) ||
        (Count > a_OfferedPacks.size())) {
        return false;
    }

    std::vector<ConfigurationData::KnownPack> SelectedPacks;
    SelectedPacks.reserve(Count);

    // 逐项读取客户端选择的 namespace、name 和 version。
    for (std::uint32_t Index = 0; Index < Count; ++Index) {
        ConfigurationData::KnownPack Pack;
        if (!ReadString(a_Packet, Offset, Pack.Namespace) || !ReadString(a_Packet, Offset, Pack.Name) ||
            !ReadString(a_Packet, Offset, Pack.Version)) {
            return false;
        }
        SelectedPacks.push_back(std::move(Pack));
    }

    // 必须完全解析载荷，不能有额外字节。
    if (Offset != a_Packet.size()) { return false; }

    // 每个选择都必须存在于服务器提供的列表中按序选取，并且不能重复选择。
    auto Offered = a_OfferedPacks.begin();
    for (const auto& Selected : SelectedPacks) {
        Offered = std::find(Offered, a_OfferedPacks.end(), Selected);
        if (Offered == a_OfferedPacks.end()) { return false; }
        ++Offered;
    }
    return true;
}

}  // namespace

bool ConfigurationData::LoadFromFile(const std::string& a_FileName, std::string& a_Error) {
    std::ifstream File(a_FileName, std::ios::binary);
    if (!File) {
        a_Error = "Could not open configuration snapshot: " + a_FileName;
        return false;
    }

    // 检查文件大小，拒绝短于文件头或超过允许上限的快照。
    File.seekg(0, std::ios::end);
    const auto FileSize = static_cast<std::streamoff>(File.tellg());
    if ((FileSize < static_cast<std::streamoff>(SnapshotHeaderSize)) || (FileSize > static_cast<std::streamoff>(MaximumSnapshotSize))) {
        a_Error = "Configuration snapshot has an invalid size.";
        return false;
    }

    // 将整个快照读入内存，后续只在此缓冲区中解析和校验。
    std::vector<std::uint8_t> Data(static_cast<std::size_t>(FileSize));
    File.seekg(0, std::ios::beg);
    if (!File.read(reinterpret_cast<char*>(Data.data()), static_cast<std::streamsize>(Data.size()))) {
        a_Error = "Could not read configuration snapshot: " + a_FileName;
        return false;
    }

    // 验证文件签名，确认输入是本程序支持的 Configuration 快照。
    static constexpr std::array<std::uint8_t, 4> SnapshotSignature{'M', 'C', 'F', 'G'};
    if (!std::equal(SnapshotSignature.begin(), SnapshotSignature.end(), Data.begin())) {
        a_Error = "Configuration snapshot has an invalid signature.";
        return false;
    }

    // 读取文件格式版本、Minecraft 协议版本和数据包数量。
    std::size_t   Offset           = 4;  // 开头4字节是"MCFG"
    std::uint16_t FormatVersion    = 0;
    std::uint32_t SnapshotProtocol = 0;
    std::uint32_t PacketCount      = 0;
    if (!ReadBigEndian16(Data, Offset, FormatVersion) || !ReadBigEndian32(Data, Offset, SnapshotProtocol) ||
        !ReadBigEndian32(Data, Offset, PacketCount) || (FormatVersion != SnapshotFormatVersion) || (SnapshotProtocol != ProtocolVersion) ||
        (PacketCount > MaximumPacketCount)) {
        a_Error = "Configuration snapshot version or protocol does not match this server.";
        return false;
    }

    std::vector<std::vector<std::uint8_t>> Packets;
    Packets.reserve(PacketCount);
    // 每个数据包前都有 4 字节长度；校验长度后再从快照中提取载荷。
    for (std::uint32_t Index = 0; Index < PacketCount; ++Index) {
        std::uint32_t PacketSize = 0;
        if (!ReadBigEndian32(Data, Offset, PacketSize) || (PacketSize == 0) || (PacketSize > MaximumPacketSize) ||
            (PacketSize > Data.size() - Offset)) {
            a_Error = "Configuration snapshot contains an invalid packet length.";
            return false;
        }

        Packets.emplace_back(Data.begin() + static_cast<std::ptrdiff_t>(Offset), Data.begin() + static_cast<std::ptrdiff_t>(Offset + PacketSize));
        Offset += PacketSize;
    }
    // 确保文件中没有未被包数量描述的尾随数据。
    if (Offset != Data.size()) {
        a_Error = "Configuration snapshot has trailing data.";
        return false;
    }

    // 按 Configuration 阶段顺序验证基础包，并提取资源包信息。
    if ((Packets.size() < 5) || !ParseFeatureFlags(Packets[0])) {
        a_Error = "Configuration snapshot is missing valid Feature Flags.";
        return false;
    }

    std::vector<KnownPack> KnownPacks;
    if (!ParseKnownPacks(Packets[1], KnownPacks)) {
        a_Error = "Configuration snapshot is missing valid Select Known Packs.";
        return false;
    }

    // Registry Data 包必须存在且名称不能重复。
    std::vector<std::vector<std::uint8_t>> RegistryPackets;
    std::set<std::string>                  RegistryNames;
    std::size_t                            Index = 2;

    while (Index < Packets.size()) {
        std::uint32_t PacketId       = 0;
        std::size_t   PacketIdOffset = 0;
        if (!ReadPacketId(Packets[Index], PacketId, PacketIdOffset) || (PacketId != ClientboundRegistryData)) { break; }

        std::string RegistryName;
        if (!ParseRegistryHeader(Packets[Index], RegistryName) || !RegistryNames.insert(RegistryName).second) {
            a_Error = "Configuration snapshot contains invalid or duplicate Registry Data.";
            return false;
        }
        RegistryPackets.push_back(std::move(Packets[Index]));
        ++Index;
    }

    // 快照必须以 Tags 和 Finish Configuration 包结束，且顺序正确。
    if (RegistryPackets.empty() || (Index + 2 != Packets.size()) || (Packets[Index].empty()) || (Packets[Index][0] != ClientboundTags) ||
        (Packets[Index + 1] != std::vector<std::uint8_t>{static_cast<std::uint8_t>(ClientboundFinishConfig)})) {
        a_Error = "Configuration snapshot must contain Registry Data, Tags, and Finish Configuration in order.";
        return false;
    }

    // 所有验证通过后再提交解析结果，避免失败时只更新对象的一部分。
    m_FeatureFlagsPacket        = std::move(Packets[0]);
    m_SelectKnownPacksPacket    = std::move(Packets[1]);
    m_RegistryDataPackets       = std::move(RegistryPackets);
    m_TagsPacket                = std::move(Packets[Index]);
    m_FinishConfigurationPacket = std::move(Packets[Index + 1]);
    m_KnownPacks                = std::move(KnownPacks);
    return true;
}

const std::vector<std::uint8_t>& ConfigurationData::GetFeatureFlagsPacket() const {
    return m_FeatureFlagsPacket;
}

const std::vector<std::uint8_t>& ConfigurationData::GetSelectKnownPacksPacket() const {
    return m_SelectKnownPacksPacket;
}

const std::vector<std::vector<std::uint8_t>>& ConfigurationData::GetRegistryDataPackets() const {
    return m_RegistryDataPackets;
}

const std::vector<std::uint8_t>& ConfigurationData::GetTagsPacket() const {
    return m_TagsPacket;
}

const std::vector<std::uint8_t>& ConfigurationData::GetFinishConfigurationPacket() const {
    return m_FinishConfigurationPacket;
}

bool ConfigurationData::IsKnownPacksResponse(const std::vector<std::uint8_t>& a_Packet) const {
    return ParseKnownPacksResponse(a_Packet, m_KnownPacks);
}
