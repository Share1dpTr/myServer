#include "Protocol/BlockRegistry.h"
#include "Protocol/ChunkDataSerializer.h"
#include "Protocol/PacketDecoding.h"
#include "World/ChunkData.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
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
    const auto ExpectedBlocks = Chunk.GetSection(0);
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
