#include "ChunkData.h"

#include <atomic>
#include <cassert>
#include <utility>

// Section 完整的存储数据
struct ChunkData::Section::Dense {
    std::array<BlockType, BlocksPerSection>                               Blocks;
    std::array<std::uint16_t, static_cast<std::size_t>(BlockType::Count)> Counts{};
    std::atomic<bool>                                                     Shared{false};

    explicit Dense(BlockType a_Block) {
        Blocks.fill(a_Block);
        Counts[static_cast<std::size_t>(a_Block)] = BlocksPerSection;
    }

    Dense(const Dense& a_Other) : Blocks(a_Other.Blocks), Counts(a_Other.Counts) {}
};

ChunkData::Section::Section(const Section& a_Other) {
    *this = a_Other;
}

// 浅拷贝，表示共享该 `Section`
ChunkData::Section& ChunkData::Section::operator=(const Section& a_Other) {
    if (this != &a_Other) {
        m_Uniform = a_Other.m_Uniform;
        m_Dense   = a_Other.m_Dense;  // 计数器+1
        if (m_Dense) { m_Dense->Shared.store(true, std::memory_order_relaxed); }
    }
    return *this;
}

BlockType ChunkData::Section::operator[](std::size_t a_Index) const {
    assert(a_Index < BlocksPerSection);
    return m_Dense ? m_Dense->Blocks[a_Index] : m_Uniform;
}

std::uint16_t ChunkData::Section::Count(BlockType a_Block) const {
    if (m_Dense == nullptr) { return m_Uniform == a_Block ? BlocksPerSection : 0; }
    return m_Dense->Counts[static_cast<std::size_t>(a_Block)];
}

std::span<const BlockType> ChunkData::Section::DenseBlocks() const {
    if (!m_Dense) { return {}; }
    return m_Dense->Blocks;
}

/**
 * @brief 修改方块前对区块的准备工作
 *
 * @return 压缩模式创建一个新的指针。被共享过的区块返回指向新副本的指针，否则返回 `nullptr`
 */
std::shared_ptr<ChunkData::Section::Dense> ChunkData::Section::PrepareWrite() const {
    if (m_Dense == nullptr) { return std::make_shared<Dense>(m_Uniform); }  // Uniform 模式分配内存
    if (m_Dense->Shared.load(std::memory_order_relaxed)) {
        // Dense模式，且该区块共享过，则创建一个指向新副本的指针
        return std::make_shared<Dense>(*m_Dense);
    }
    return nullptr;  // 未发布，可以直接修改 Section::m_Dense
}

// 保证 `m_Dense` 可以被安全的写入
void ChunkData::Section::EnsureWritable() {
    if (auto Copy = PrepareWrite()) { m_Dense = std::move(Copy); }
}

// 更新方块
void ChunkData::Section::SetPrepared(std::size_t a_Index, BlockType a_Block) {
    assert(m_Dense && !m_Dense->Shared.load(std::memory_order_relaxed));
    auto& Current = m_Dense->Blocks[a_Index];
    --m_Dense->Counts[static_cast<std::size_t>(Current)];
    ++m_Dense->Counts[static_cast<std::size_t>(a_Block)];
    Current = a_Block;
}

// 如果整个区块被同一种方块填充，则压缩该区块
void ChunkData::Section::Compact(BlockType a_Block) {
    if (m_Dense && Count(a_Block) == BlocksPerSection) {
        m_Uniform = a_Block;
        m_Dense.reset();
    }
}

std::size_t ChunkData::BlockIndex(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) {
    assert((a_LocalX >= 0) && (a_LocalX < ChunkCoordinates::Width));
    assert((a_LocalZ >= 0) && (a_LocalZ < ChunkCoordinates::Width));
    assert(IsValidY(a_Y));

    return static_cast<std::size_t>(a_Y - MinY) * ColumnCount + static_cast<std::size_t>(a_LocalZ) * SectionSize + static_cast<std::size_t>(a_LocalX);
}

BlockType ChunkData::GetBlock(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ) const {
    const auto Index = BlockIndex(a_LocalX, a_Y, a_LocalZ);
    return m_Sections[Index / BlocksPerSection][Index % BlocksPerSection];
}

void ChunkData::WritePreparedBlock(std::size_t a_Index, BlockType a_Block) {
    m_Sections[a_Index / BlocksPerSection].SetPrepared(a_Index % BlocksPerSection, a_Block);

    // 仅删除列顶方块时才需要向下搜索；全空气段按段跳过。
    const auto Column  = a_Index % ColumnCount;
    const auto Top     = a_Index / ColumnCount + 1;
    auto&      Surface = m_Heights[Column];
    if (a_Block != BlockType::Air) {
        if (Top > Surface) { Surface = static_cast<std::uint16_t>(Top); }
    } else if (Top == Surface) {  // 当被破坏的方块恰好是当前列的最高方块时，需要向下寻找新的最高方块
        --Surface;
        while (Surface > 0) {
            const std::size_t Y     = Surface - 1;
            const auto&       Below = m_Sections[Y / SectionSize];
            if (Below.NonAirCount() == 0) {  // 全是空气就跳过这个Section
                Surface = static_cast<std::uint16_t>(Y / SectionSize * SectionSize);
            } else if (Below[(Y % SectionSize) * ColumnCount + Column] != BlockType::Air) {
                break;
            } else {
                --Surface;
            }
        }
    }
}

void ChunkData::SetBlock(std::int32_t a_LocalX, std::int32_t a_Y, std::int32_t a_LocalZ, BlockType a_Block) {
    const auto Index   = BlockIndex(a_LocalX, a_Y, a_LocalZ);
    auto&      Segment = m_Sections[Index / BlocksPerSection];
    if (Segment[Index % BlocksPerSection] == a_Block) { return; }
    Segment.EnsureWritable();
    WritePreparedBlock(Index, a_Block);
    Segment.Compact(a_Block);
}

/**
 * @brief 遍历当前 Chunk 内本次需要修改的所有方块，提前为涉及的 Section 准备可写内存，但不实际修改方块数据。
 *
 * @param[in] a_Edits 当前一个 Chunk 内，本次准备提交的所有方块修改记录
 * @return 一组 `Dense` 表示一个区块，数组内若有元素为 `nullptr` 则表明该 `Dense` 未共享过，可以直接修改 `Section::m_Dense`
 */
ChunkData::PreparedSections ChunkData::PrepareEdits(std::span<const BlockEdit> a_Edits) const {
    PreparedSections Prepared{};
    for (const auto& Edit : a_Edits) {
        const auto Index = BlockIndex(Edit.LocalX, Edit.Y, Edit.LocalZ) / BlocksPerSection;
        if (!Prepared[Index]) { Prepared[Index] = m_Sections[Index].PrepareWrite(); }
    }
    return Prepared;
}

// 批量修改方块 (不循环调用 SetBlock()，方便统一压缩区块)
void ChunkData::ApplyEdits(std::span<const BlockEdit> a_Edits, PreparedSections&& a_Prepared) {
    for (const auto& Edit : a_Edits) {
        const auto Index   = BlockIndex(Edit.LocalX, Edit.Y, Edit.LocalZ);
        const auto Segment = Index / BlocksPerSection;

        // 被共享过的 `Dense` 需要用新的备份替换掉，保证不在旧数据上修改
        if (a_Prepared[Segment] != nullptr) { m_Sections[Segment].m_Dense = std::move(a_Prepared[Segment]); }
        WritePreparedBlock(Index, Edit.Block);
    }
    for (const auto& Edit : a_Edits) { m_Sections[BlockIndex(Edit.LocalX, Edit.Y, Edit.LocalZ) / BlocksPerSection].Compact(Edit.Block); }
}

void ChunkData::FillLayer(std::int32_t a_Y, BlockType a_Block) {
    const auto Start    = BlockIndex(0, a_Y, 0);
    auto&      Segment  = m_Sections[Start / BlocksPerSection];
    bool       Prepared = false;
    for (std::size_t Column = 0; Column < ColumnCount; ++Column) {
        if (Segment[Start % BlocksPerSection + Column] == a_Block) { continue; }
        if (!Prepared) {
            Segment.EnsureWritable();
            Prepared = true;
        }
        WritePreparedBlock(Start + Column, a_Block);
    }
    Segment.Compact(a_Block);
}
