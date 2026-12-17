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

// 构造新的区块
std::shared_ptr<ChunkData> ChunkManager::Prepare(ChunkCoordinates a_Chunk) {
    auto Data = std::make_shared<ChunkData>(a_Chunk);
    {
        const std::lock_guard Lock(m_GeneratorMutex);
        m_Generator(*Data);
    }
    if (m_Storage) { m_Storage->Apply(*Data); }  // 恢复保存的修改操作
    return Data;
}

/**
 * @brief 确保指定区块已加载，并刷新其最后访问时间。
 *
 * 区块未加载时，首个请求线程在世界锁外生成地形、重放存档，再持锁发布区块并初始化物理模拟。
 * 同一区块的并发请求等待本次加载完成。加载失败时，加载线程和等待线程都会抛出相应异常。
 *
 * @param a_Chunk 目标区块坐标。
 * @param[in,out] a_Lock 调用方已持有的世界锁。加载或等待期间会临时释放，返回或传播加载异常前会重新获取。
 * @param a_Age 世界当前 Tick 计数，用于在访问或发布区块时读取最新时刻。
 * @note 其他区块可能在解锁期间被回收，调用后应重新获取其引用或迭代器。
 */
void ChunkManager::EnsureLoaded(ChunkCoordinates a_Chunk, std::unique_lock<std::mutex>& a_Lock, const std::atomic<std::uint64_t>& a_Age) {
    while (true) {
        if (const auto Existing = m_Chunks.find(a_Chunk); Existing != m_Chunks.end()) {
            Existing->second.LastUsedTick = a_Age.load(std::memory_order_relaxed);
            return;
        }
        // 如果其他线程正在加载当前区块，那么当前线程就等待它加载完成，而不是重复加载。
        if (const auto It = m_Loading.find(a_Chunk); It != m_Loading.end()) {
            const auto State = It->second;
            State->Ready.wait(a_Lock, [&] { return State->Done; });
            if (State->Error) { std::rethrow_exception(State->Error); }
            continue;
        }
        break;
    }

    const auto State = std::make_shared<LoadState>();
    m_Loading.emplace(a_Chunk, State);
    try {
        a_Lock.unlock();
        auto Data = Prepare(a_Chunk);
        a_Lock.lock();

        // 使用实际发布时刻安排模拟和回收，不能使用慢加载之前的旧 Tick。
        const auto Tick  = a_Age.load(std::memory_order_relaxed);
        Data->m_Revision = m_NextRevision++;
        m_Chunks.emplace(a_Chunk, CachedChunk{Data, Tick});
        m_OnLoaded(*Data, Tick);
    } catch (...) {
        if (!a_Lock.owns_lock()) { a_Lock.lock(); }
        State->Error = std::current_exception();
        m_Chunks.erase(a_Chunk);
        if (m_Storage) { m_Storage->Forget(a_Chunk); }
    }
    m_Loading.erase(a_Chunk);
    State->Done = true;
    State->Ready.notify_all();
    if (State->Error) { std::rethrow_exception(State->Error); }
}

// 调用方已确保区块就绪，发布后写入必须保留快照。
ChunkManager::Snapshot ChunkManager::GetSnapshot(ChunkCoordinates a_Chunk) {
    auto& Entry     = m_Chunks.at(a_Chunk);
    Entry.Published = true;
    return Entry.Data;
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

// 修改区块，保存修改到磁盘(目前只保存修改操作)
bool ChunkManager::Commit(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) {
    auto& Entry    = m_Chunks.at(a_Chunk);
    // 入队前准备 COW 所需的内存，拒绝整批时不修改内存版本。
    auto  Copy     = Entry.Published ? std::make_shared<ChunkData>(*Entry.Data) : nullptr;
    auto& Data     = Copy ? *Copy : *Entry.Data;
    auto  Prepared = Data.PrepareEdits(a_Edits);

    // 保存区块
    if (m_Saves) {  // 异步模式保存
        if (!m_Saves->Enqueue(a_Chunk, m_NextRevision, a_Edits)) { return false; }
    } else if (m_Storage) {  // 同步模式保存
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
        if (a_Tick - Chunk.LastUsedTick < IdleTicks || Chunk.HasUnsavedEdits || a_IsInUse(Coordinates) ||
            (m_Saves && m_Saves->IsDirty(Coordinates))) {
            return false;
        }
        if (m_Storage) { m_Storage->Forget(Coordinates); }
        return true;
    });
}
