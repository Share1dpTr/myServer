#include "ChunkManager.h"

#include <iostream>
#include <stdexcept>
#include <system_error>
#include <utility>

ChunkManager::ChunkManager(Generator a_Generator, std::unique_ptr<IChunkStorage> a_Storage, OnLoaded a_OnLoaded, SaveMode a_Mode)
    : m_Generator(std::move(a_Generator)), m_Storage(std::move(a_Storage)), m_OnLoaded(std::move(a_OnLoaded)) {
    if (!m_Generator || !m_OnLoaded) { throw std::invalid_argument("Missing chunk generator or load callback"); }
    if (m_Storage && a_Mode == SaveMode::Asynchronous) { m_Saves = std::make_unique<ChunkSaveQueue>(*m_Storage); }
}

/**
 * @brief 从 `m_Chunks` 获取 `a_Coordinates` 对应的区块数据，并注册该区块内的所有物理事件。如果不存在则新增一个区块
 * @return 对应区块数据 `ChunkData` 的引用
 * @note 需要由调用方保证互斥操作
 */
ChunkManager::CachedChunk& ChunkManager::GetEntry(ChunkCoordinates a_Chunk, std::uint64_t a_Tick) {
    if (const auto Existing = m_Chunks.find(a_Chunk); Existing != m_Chunks.end()) {
        Existing->second.LastUsedTick = a_Tick;
        return Existing->second;
    }
    auto Data = std::make_shared<ChunkData>(a_Chunk);
    m_Generator(*Data);
    if (m_Storage) { m_Storage->Apply(*Data); }
    Data->m_Revision = m_NextRevision++;
    auto& Entry      = m_Chunks.emplace(a_Chunk, CachedChunk{std::move(Data), a_Tick}).first->second;
    m_OnLoaded(*Entry.Data, a_Tick);
    return Entry;
}

/**
 * @brief 获取区块的只读智能指针，更新 `LastUsedTick` 以及注册该区块内的所有物理事件，并将当前版本 `Published` 标记为已发布。
 *
 * 主要配合 COW 机制使用
 * @param[in] a_Chunk 需要获取的区块坐标
 * @param[in] a_Tick 调用该函数时的 Tick 时刻，用于刷新最后使用时间。
 *
 * @return 返回区块数据的共享指针作为快照
 */
ChunkManager::Snapshot ChunkManager::GetSnapshot(ChunkCoordinates a_Chunk, std::uint64_t a_Tick) {
    auto& Entry     = GetEntry(a_Chunk, a_Tick);
    Entry.Published = true;
    return Entry.Data;
}

/**
 * @brief 获取区块数据并更新 `LastUsedTick` 以及注册该区块内的所有物理事件，如果不存在则自动生成并加载
 *
 * 主要用于普通方块的访问，例如玩家查询某个方块时，在 `World::GetBlock()` 中使用。
 * @param[in] a_Chunk 需要获取的区块坐标
 * @param[in] a_Tick 调用该函数时的 Tick 时刻，用于刷新最后使用时间。
 * @return 返回区块的只读引用，不可以修改
 */
const ChunkData& ChunkManager::GetOrLoad(ChunkCoordinates a_Chunk, std::uint64_t a_Tick) {
    return *GetEntry(a_Chunk, a_Tick).Data;
}

/**
 * @brief 从已经加载的区块中获取区块数据，并且不修改区块内的任何数据
 *
 * 例如沙子物理模拟需要访问已经加载的区块
 * @param[in] a_Chunk 需要获取的区块坐标
 * @return 返回区块的只读引用，不可以修改，如果不存在将会抛出 `std::out_of_range` 异常
 */
const ChunkData& ChunkManager::Loaded(ChunkCoordinates a_Chunk) const {
    return *m_Chunks.at(a_Chunk).Data;
}

bool ChunkManager::Commit(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) {
    auto& Entry    = m_Chunks.at(a_Chunk);
    // 入队前准备 COW 所需的内存，拒绝整批时不修改内存版本。
    auto  Copy     = Entry.Published ? std::make_shared<ChunkData>(*Entry.Data) : nullptr;
    auto& Data     = Copy ? *Copy : *Entry.Data;
    auto  Prepared = Data.PrepareEdits(a_Edits);
    if (m_Saves) {
        if (!m_Saves->Enqueue(a_Chunk, m_NextRevision, a_Edits)) { return false; }
    } else if (m_Storage) {
        try {
            m_Storage->SaveBlocks(a_Chunk, a_Edits);
        } catch (const std::system_error& Error) {
            std::cerr << "Could not save chunk (" << a_Chunk.X << ", " << a_Chunk.Z << "): " << Error.what() << '\n';
            return false;
        }
    } else if (!Entry.HasUnsavedEdits) {
        // 无存储后端时，未保存的区块不会被回收。
        Entry.HasUnsavedEdits = true;
        ++m_DirtyCount;
    }
    Data.ApplyEdits(a_Edits, std::move(Prepared));
    Data.m_Revision = m_NextRevision++;
    if (Copy) {
        Entry.Data      = std::move(Copy);
        Entry.Published = false;
    }
    return true;
}

// 刷新指定区块的最后使用时间，重新计算空闲时间。比如当一个玩家最后离开区块，当最后一个订阅者离开区块时，会通过 `BlockUpdateDispatcher::m_OnIdle`
// 回调调用该函数。
void ChunkManager::Touch(ChunkCoordinates a_Chunk, std::uint64_t a_Tick) {
    m_Chunks.at(a_Chunk).LastUsedTick = a_Tick;
}

// 定期回收长期闲置的区块，防止玩家跑图导致内存占用不断增长
void ChunkManager::EvictIdle(std::uint64_t a_Tick, const std::function<bool(ChunkCoordinates)>& a_IsInUse) {
    constexpr std::uint64_t EvictionInterval = 20;
    constexpr std::uint64_t IdleTicks        = 600;
    if (a_Tick % EvictionInterval != 0) { return; }
    std::erase_if(m_Chunks, [&](const auto& Entry) {
        const auto& [Coordinates, Chunk] = Entry;
        return a_Tick - Chunk.LastUsedTick >= IdleTicks && !Chunk.HasUnsavedEdits && !a_IsInUse(Coordinates) &&
               (!m_Saves || !m_Saves->IsDirty(Coordinates));
    });
}
