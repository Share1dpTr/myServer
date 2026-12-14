#include "Protocol/BlockRegistry.h"
#include "Protocol/ChunkDataSerializer.h"
#include "Protocol/PacketDecoding.h"
#include "World/ChunkData.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <random>
#include <span>
#include <vector>

namespace {

using PacketDecoding::ReadBigEndian;
using PacketDecoding::ReadVarInt;

std::span<const std::uint8_t> ReadSections(std::span<const std::uint8_t> a_Packet) {
    std::size_t Offset = 0;
    std::uint32_t PacketId = 0, ChunkX = 0, ChunkZ = 0, Heightmaps = 0;
    if (!ReadVarInt(a_Packet, Offset, PacketId) || PacketId != 0x2c ||
        !ReadBigEndian(a_Packet, Offset, ChunkX) || !ReadBigEndian(a_Packet, Offset, ChunkZ) ||
        !ReadVarInt(a_Packet, Offset, Heightmaps)) { return {}; }

    for (std::uint32_t Map = 0; Map < Heightmaps; ++Map) {
        std::uint32_t Type = 0, WordCount = 0;
        if (!ReadVarInt(a_Packet, Offset, Type) || !ReadVarInt(a_Packet, Offset, WordCount) ||
            WordCount > (a_Packet.size() - Offset) / sizeof(std::uint64_t)) { return {}; }
        Offset += WordCount * sizeof(std::uint64_t);
    }

    std::uint32_t SectionBytes = 0;
    if (!ReadVarInt(a_Packet, Offset, SectionBytes) || SectionBytes > a_Packet.size() - Offset) { return {}; }
    return a_Packet.subspan(Offset, SectionBytes);
}

bool TestUniformSections() {
    ChunkData Chunk({0, 0});
    for (std::size_t I = 0; I < ChunkData::SectionCount; ++I) {
        const auto& Section = Chunk.GetSection(I);
        if (!Section.IsUniform() || !Section.DenseBlocks().empty() || Section.NonAirCount() != 0 ||
            Section[ChunkData::BlocksPerSection - 1] != BlockType::Air) { return false; }
    }

    // 用非零、多字节的方块状态 ID 验证统一段不只适用于空气。
    constexpr auto Solid = BlockType::RootedDirt;
    for (int Y = ChunkData::MinY; Y < ChunkData::MinY + 16; ++Y) { Chunk.FillLayer(Y, Solid); }
    const auto& Bottom = Chunk.GetSection(0);
    if (!Bottom.IsUniform() || Bottom.NonAirCount() != 4096 || Bottom[4095] != Solid) { return false; }
    const auto Packet = Protocol774::SerializeChunk(Chunk);
    const auto Sections = ReadSections(Packet);
    std::size_t Offset = 0;
    std::uint16_t Count = 0;
    std::uint8_t Bits = 0;
    std::uint32_t Id = 0;
    if (!ReadBigEndian(Sections, Offset, Count) || Count != 4096 ||
        !ReadBigEndian(Sections, Offset, Bits) || Bits != 0 ||
        !ReadVarInt(Sections, Offset, Id) || Id != Protocol774::IdsFor(Solid).StateId) { return false; }

    Chunk.SetBlock(15, -49, 15, BlockType::Air);
    if (Bottom.IsUniform() || Bottom.NonAirCount() != 4095 || Bottom.Count(Solid) != 4095 ||
        Chunk.GetSurfaceHeights()[255] != 15 || Chunk.GetSurfaceHeights()[254] != 16) { return false; }
    Chunk.SetBlock(15, -49, 15, Solid);
    if (!Bottom.IsUniform() || !Bottom.DenseBlocks().empty() || Protocol774::SerializeChunk(Chunk) != Packet) { return false; }

    // 清除最高方块后应跳过中间的空段，直到找到下一层实体方块。
    Chunk.SetBlock(15, 319, 15, BlockType::Stone);
    if (Chunk.GetSurfaceHeights()[255] != ChunkData::Height) { return false; }
    Chunk.SetBlock(15, 319, 15, BlockType::Air);
    if (!Chunk.GetSection(23).IsUniform() || Chunk.GetSurfaceHeights()[255] != 16) { return false; }
    for (int Y = -49; Y >= ChunkData::MinY; --Y) { Chunk.FillLayer(Y, BlockType::Air); }
    return Bottom.IsUniform() && Bottom.NonAirCount() == 0 && Chunk.GetSurfaceHeights() == ChunkData::Heightmap{};
}

bool TestMixedTerrain() {
    // 用原来的连续数组作对照，覆盖 24 段均为混合段、整层覆盖和逐格删除。
    ChunkData Chunk({0, 0});
    std::vector<BlockType> Reference(ChunkData::ColumnCount * ChunkData::Height, BlockType::Air);
    std::minstd_rand Random(774);
    for (int Step = 0; Step < 20000; ++Step) {
        const auto Y = Random() % ChunkData::Height;
        const int WorldY = ChunkData::MinY + static_cast<int>(Y);
        const auto Block = Step % 3 == 0 ? BlockType::Air : Protocol774::Blocks[Random() % Protocol774::Blocks.size()].Type;
        const auto Start = Y * ChunkData::ColumnCount;
        if (Step % 101 == 0) {
            Chunk.FillLayer(WorldY, Block);
            std::fill_n(Reference.begin() + Start, ChunkData::ColumnCount, Block);
        } else {
            const auto Column = Random() % ChunkData::ColumnCount;
            Chunk.SetBlock(Column % ChunkData::SectionSize, WorldY, Column / ChunkData::SectionSize, Block);
            Reference[Start + Column] = Block;
        }
    }
    ChunkData::Heightmap Heights{};
    for (std::size_t I = 0; I < ChunkData::SectionCount; ++I) {
        const auto& Section = Chunk.GetSection(I);
        if (Section.IsUniform()) { return false; }
        std::array<std::uint16_t, Protocol774::Blocks.size()> Counts{};
        for (std::size_t Local = 0; Local < ChunkData::BlocksPerSection; ++Local) {
            const auto Index = I * ChunkData::BlocksPerSection + Local;
            const auto Block = Reference[Index];
            if (Section[Local] != Block) { return false; }
            ++Counts[static_cast<std::size_t>(Block)];
            if (Block != BlockType::Air) {
                Heights[Index % ChunkData::ColumnCount] = static_cast<std::uint16_t>(Index / ChunkData::ColumnCount + 1);
            }
        }
        for (const auto& Block : Protocol774::Blocks) {
            if (Section.Count(Block.Type) != Counts[static_cast<std::size_t>(Block.Type)]) { return false; }
        }
    }
    return Heights == Chunk.GetSurfaceHeights();
}

bool TestPalette(std::size_t a_States, unsigned a_ExpectedBits) {
    ChunkData Chunk({0, 0});
    constexpr auto BlockCount = ChunkData::BlocksPerSection;
    constexpr auto Width = ChunkData::SectionSize;
    std::uint16_t NonAir = 0;
    for (std::size_t Index = 0; Index < BlockCount; ++Index) {
        // 逆序重复填充各状态，覆盖每个打包字及最后一个不足整字的分组。
        const auto Block = Protocol774::Blocks[a_States - 1 - Index % a_States].Type;
        Chunk.SetBlock(Index % Width, ChunkData::MinY + static_cast<int>(Index / (Width * Width)), Index / Width % Width, Block);
        if (Block != BlockType::Air) { ++NonAir; }
    }

    const auto Packet = Protocol774::SerializeChunk(Chunk);
    const auto Sections = ReadSections(Packet);
    std::size_t Offset = 0;
    std::uint16_t Count = 0;
    std::uint8_t Bits = 0;
    std::uint32_t PaletteSize = 0;
    if (!ReadBigEndian(Sections, Offset, Count) || Count != NonAir ||
        !ReadBigEndian(Sections, Offset, Bits) || Bits != a_ExpectedBits ||
        !ReadVarInt(Sections, Offset, PaletteSize) || PaletteSize != a_States) { return false; }

    std::vector<std::uint32_t> Palette(PaletteSize);
    for (auto& State : Palette) {
        if (!ReadVarInt(Sections, Offset, State)) { return false; }
    }

    const unsigned EntriesPerWord = 64 / Bits;
    const auto Mask = (std::uint64_t{1} << Bits) - 1;
    std::uint64_t Word = 0;
    const auto& ExpectedBlocks = Chunk.GetSection(0);
    for (std::size_t Index = 0; Index < BlockCount; ++Index) {
        const auto Entry = Index % EntriesPerWord;
        if (Entry == 0 && !ReadBigEndian(Sections, Offset, Word)) { return false; }
        const auto PaletteIndex = (Word >> (Entry * Bits)) & Mask;
        if (PaletteIndex >= Palette.size() || Palette[PaletteIndex] != Protocol774::IdsFor(ExpectedBlocks[Index]).StateId) {
            std::cerr << "Wrong block state at section index " << Index << '\n';
            return false;
        }
    }

    for (std::size_t Section = 0; Section < ChunkData::SectionCount; ++Section) {
        std::uint32_t State = 0, Biome = 0;
        if (Section != 0 &&
            (!ReadBigEndian(Sections, Offset, Count) || Count != 0 || !ReadBigEndian(Sections, Offset, Bits) || Bits != 0 ||
             !ReadVarInt(Sections, Offset, State) || State != 0)) { return false; }
        if (!ReadBigEndian(Sections, Offset, Bits) || Bits != 0 || !ReadVarInt(Sections, Offset, Biome) || Biome != 40) { return false; }
    }
    return Offset == Sections.size();
}

}  // namespace

int main() {
    if (!TestUniformSections()) { std::cerr << "Uniform section or heightmap mismatch\n"; return 1; }
    if (!TestMixedTerrain()) { std::cerr << "Mixed terrain differs from dense reference\n"; return 1; }
    struct PaletteCase {
        std::size_t States;
        unsigned Bits;
    };
    constexpr std::array Cases{
        PaletteCase{16, 4}, PaletteCase{17, 5}, PaletteCase{32, 5}, PaletteCase{33, 6},
        PaletteCase{64, 6}, PaletteCase{65, 7}, PaletteCase{128, 7}, PaletteCase{129, 8},
    };
    for (const auto& Case : Cases) {
        if (!TestPalette(Case.States, Case.Bits)) {
            std::cerr << "Failed palette test for " << Case.States << " states at " << Case.Bits << " bits\n";
            return 1;
        }
    }
}
