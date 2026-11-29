// ConfigurationData.h

// Declares the protocol configuration snapshot loaded by the server

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

class ConfigurationData {
   public:
    struct KnownPack {
        std::string Namespace;
        std::string Name;
        std::string Version;

        bool operator==(const KnownPack&) const = default;
    };

    /**
     * @brief 从二进制快照文件加载并验证 Configuration 阶段数据包。
     * @param a_FileName 快照文件路径。
     * @param a_Error 输出参数；加载失败时保存具体错误原因。
     * @return 快照结构、版本、协议、包顺序和载荷均有效时返回 true；
     *         否则返回 false。
     */
    bool LoadFromFile(const std::string& a_FileName, std::string& a_Error);

    const std::vector<std::uint8_t>&              GetFeatureFlagsPacket() const;
    const std::vector<std::uint8_t>&              GetSelectKnownPacksPacket() const;
    const std::vector<std::vector<std::uint8_t>>& GetRegistryDataPackets() const;
    const std::vector<std::uint8_t>&              GetTagsPacket() const;
    const std::vector<std::uint8_t>&              GetFinishConfigurationPacket() const;

    bool IsKnownPacksResponsePayload(std::span<const std::uint8_t> a_Payload) const;

   private:
    std::vector<std::uint8_t>              m_FeatureFlagsPacket;
    std::vector<std::uint8_t>              m_SelectKnownPacksPacket;
    std::vector<std::vector<std::uint8_t>> m_RegistryDataPackets;
    std::vector<std::uint8_t>              m_TagsPacket;
    std::vector<std::uint8_t>              m_FinishConfigurationPacket;
    std::vector<KnownPack>                 m_KnownPacks;
};
