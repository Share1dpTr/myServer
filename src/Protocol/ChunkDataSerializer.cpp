#include "ChunkDataSerializer.h"

#include "../World/ChunkData.h"
#include "BlockRegistry.h"
#include "PacketEncoding.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <span>

namespace {

using PacketEncoding::AppendByte;
using PacketEncoding::AppendInt32;
using PacketEncoding::AppendUInt16;
using PacketEncoding::AppendUInt64;
using PacketEncoding::AppendVarInt;
using Protocol774::Blocks;

constexpr std::uint32_t                ClientboundChunkDataAndLight = 0x2c;
// Registry IDs in the order of Biome.
constexpr std::array<std::uint32_t, 1> BiomeIds{40};

static_assert(Blocks.size() <= 256);  // 协议的间接调色板最多使用 8 位。

/**
 * @brief 将定宽整数从低位到高位打包到 64 位整数，再按大端序追加到缓冲区。
 * @param[in,out] a_Output 接收打包结果的缓冲区。
 * @param[in] a_Count 待打包的值的数量。
 * @param[in] a_Bits 每个值占用的位数，范围为 1～64。
 * @param[in] a_ValueAt 按从 0 开始的索引取值，返回值须能用 a_Bits 位表示。
 */
void AppendPackedValues(std::vector<std::uint8_t>& a_Output, std::size_t a_Count, unsigned a_Bits, auto a_ValueAt) {
    std::uint64_t Word  = 0;
    unsigned      Shift = 0;

    for (std::size_t Index = 0; Index < a_Count; ++Index) {
        Word |= static_cast<std::uint64_t>(a_ValueAt(Index)) << Shift;
        Shift += a_Bits;
        // 下一个值放不下时写出当前整数，余下的高位补零。
        if (Shift + a_Bits > 64) {
            AppendUInt64(a_Output, Word);
            Word  = 0;
            Shift = 0;
        }
    }
    // 写出最后一个尚未写入的 64 位整数。
    if (Shift != 0) { AppendUInt64(a_Output, Word); }
}

/**
 * @brief 追加一个区块段的非空气方块数、方块状态调色板及其索引数据。
 * @param[in,out] a_Output 接收区块段方块数据的缓冲区。
 * @param[in] a_Blocks 区块段的 4096 个方块ID，按 X、Z、Y 的顺序排列，X 变化最快。
 */
void AppendBlockStates(std::vector<std::uint8_t>& a_Output, std::span<const BlockType, ChunkData::BlocksPerSection> a_Blocks) {
    std::array<std::uint16_t, Blocks.size()> BlockCounts{};

    for (const auto Block : a_Blocks) { ++BlockCounts[static_cast<std::size_t>(Block)]; }
    const auto AirCount = BlockCounts[static_cast<std::size_t>(BlockType::Air)];

    AppendUInt16(a_Output, static_cast<std::uint16_t>(a_Blocks.size() - AirCount));

    // PaletteIndices 将方块类型映射到本段的调色板下标，Palette 存放协议注册表 ID。
    std::array<std::uint8_t, Blocks.size()>  PaletteIndices{};
    std::array<std::uint32_t, Blocks.size()> Palette{};
    std::size_t                                     PaletteSize = 0;

    // 剔除不存在方块ID
    for (std::size_t Type = 0; Type < BlockCounts.size(); ++Type) {
        if (BlockCounts[Type] == 0) { continue; }
        PaletteIndices[Type]   = static_cast<std::uint8_t>(PaletteSize);
        Palette[PaletteSize++] = Blocks[Type].StateId;
    }

    if (PaletteSize == 1) {
        // 单值调色板的位宽为 0，唯一的方块状态 ID 适用于整个区块段。
        AppendByte(a_Output, 0);
        AppendVarInt(a_Output, Palette.front());
        return;
    }

    // 间接调色板先写位宽、条目数和注册表 ID，再逐方块打包调色板下标。
    const auto BlockPaletteBits = std::max<unsigned>(4, std::bit_width(PaletteSize - 1));
    AppendByte(a_Output, static_cast<std::uint8_t>(BlockPaletteBits));
    AppendVarInt(a_Output, PaletteSize);
    for (std::size_t Index = 0; Index < PaletteSize; ++Index) { AppendVarInt(a_Output, Palette[Index]); }
    AppendPackedValues(a_Output, a_Blocks.size(), BlockPaletteBits,
                       [&](std::size_t a_Index) { return PaletteIndices[static_cast<std::size_t>(a_Blocks[a_Index])]; });
}

/**
 * @brief 追加区块的三个高度图，每张图按列记录最高方块上方一格的高度。
 * @param[in,out] a_Output 接收高度图数据的缓冲区。
 * @param[in] a_Heights 按列存放相对世界最低 Y 的高度，空列为 0。
 */
void AppendHeightmaps(std::vector<std::uint8_t>& a_Output, const ChunkData::Heightmap& a_Heights) {
    // 当前区块高度为 384，编码范围为 0～384，每列占 9 位，每个 64 位整数容纳 7 列。
    constexpr auto                         BitsPerHeight  = std::bit_width(ChunkData::Height);
    constexpr auto                         EntriesPerLong = 64 / BitsPerHeight;
    constexpr auto                         LongCount      = (ChunkData::ColumnCount + EntriesPerLong - 1) / EntriesPerLong;
    // 当前支持的非空气方块都是实心方块，三个高度图可复用同一组列高。
    // 协议类型 4、5、1 对应 MOTION_BLOCKING、MOTION_BLOCKING_NO_LEAVES、WORLD_SURFACE。
    constexpr std::array<std::uint32_t, 3> HeightmapTypes{4, 5, 1};
    std::vector<std::uint8_t>              PackedHeights;

    PackedHeights.reserve(LongCount * sizeof(std::uint64_t));
    AppendPackedValues(PackedHeights, a_Heights.size(), BitsPerHeight, [&](std::size_t a_Index) { return a_Heights[a_Index]; });
    AppendVarInt(a_Output, HeightmapTypes.size());

    for (const auto Type : HeightmapTypes) {
        // 每张高度图依次写入类型、64 位整数的数量和打包数据。
        AppendVarInt(a_Output, Type);
        AppendVarInt(a_Output, LongCount);
        a_Output.insert(a_Output.end(), PackedHeights.begin(), PackedHeights.end());
    }
}

/**
 * @brief 追加区块的光照掩码和数组，为所有光照段写入统一的天空光。
 * @param[in,out] a_Output 接收光照数据的缓冲区。
 * @param[in] a_SkyLightLevel 每个方块的天空光等级，范围为 0～15。
 */
void AppendLight(std::vector<std::uint8_t>& a_Output, std::uint8_t a_SkyLightLevel) {
    // 光照段覆盖全部区块段，并在世界高度范围的上下各多出一段。
    constexpr auto LightSectionCount = ChunkData::SectionCount + 2;
    constexpr auto LightSectionMask  = (std::uint64_t{1} << LightSectionCount) - 1;
    constexpr auto LightArraySize    = ChunkData::BlocksPerSection / 2;

    // 每个掩码先写入 64 位整数的数量。每一位对应一个光照段，从最低段起编号。
    AppendVarInt(a_Output, 1);  // 天空光掩码，所有段都有天空光数组。
    AppendUInt64(a_Output, LightSectionMask);
    AppendVarInt(a_Output, 0);  // 方块光掩码，方块光数组数量为零。
    AppendVarInt(a_Output, 0);  // 空天空光掩码，没有标记为空的天空光段。
    AppendVarInt(a_Output, 1);  // 空方块光掩码，所有段的方块光均为零。
    AppendUInt64(a_Output, LightSectionMask);

    // 每个方块占 4 位，一个字节存两个相同的光照等级。
    const auto PackedLight = static_cast<std::uint8_t>((a_SkyLightLevel << 4) | a_SkyLightLevel);
    AppendVarInt(a_Output, LightSectionCount);
    for (std::size_t Section = 0; Section < LightSectionCount; ++Section) {
        AppendVarInt(a_Output, LightArraySize);
        a_Output.insert(a_Output.end(), LightArraySize, PackedLight);
    }
    AppendVarInt(a_Output, 0);  // 方块光数组数量。
}

}  // namespace

std::vector<std::uint8_t> Protocol774::SerializeChunk(const ChunkData& a_Chunk) {
    std::vector<std::uint8_t> Payload;
    AppendVarInt(Payload, ClientboundChunkDataAndLight);
    AppendInt32(Payload, a_Chunk.m_Coordinates.X);
    AppendInt32(Payload, a_Chunk.m_Coordinates.Z);

    AppendHeightmaps(Payload, a_Chunk.GetSurfaceHeights());

    std::vector<std::uint8_t> Sections;
    const auto                BiomeId = BiomeIds[static_cast<std::size_t>(a_Chunk.m_UniformBiome)];

    for (std::size_t Section = 0; Section < ChunkData::SectionCount; ++Section) {
        AppendBlockStates(Sections, a_Chunk.GetSection(Section));
        AppendByte(Sections, 0);  // Single-value biome palette.
        AppendVarInt(Sections, BiomeId);
    }
    AppendVarInt(Payload, static_cast<std::uint32_t>(Sections.size()));
    Payload.insert(Payload.end(), Sections.begin(), Sections.end());

    AppendVarInt(Payload, 0);  // Block entities.
    AppendLight(Payload, a_Chunk.m_SkyLightLevel);
    return Payload;
}
