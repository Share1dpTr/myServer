#include "ChunkManager.h"
#include "../Concurrency/ThreadPool.h"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <utility>

ChunkManager::ChunkManager(Generator                      a_Generator,
                           std::unique_ptr<IChunkStorage> a_Storage,
                           OnLoaded                       a_OnLoaded,
                           SaveMode                       a_Mode,
                           bool                           a_ParallelGeneration)
    : m_ParallelGeneration(a_ParallelGeneration),
      m_Generator(std::move(a_Generator)),
      m_Storage(std::move(a_Storage)),
      m_OnLoaded(std::move(a_OnLoaded)) {
    if (!m_Generator || !m_OnLoaded) { throw std::invalid_argument("Missing chunk generator or load callback"); }
    if (m_Storage && a_Mode == SaveMode::Asynchronous) { m_Saves = std::make_unique<ChunkSaveQueue>(*m_Storage); }
}

// 构造新的区块
std::shared_ptr<ChunkData> ChunkManager::Prepare(ChunkCoordinates a_Chunk) {
    auto Data = std::make_shared<ChunkData>(a_Chunk);
    if (m_ParallelGeneration) {
        m_Generator(*Data);
    } else {
        const std::lock_guard Lock(m_GeneratorMutex);
        m_Generator(*Data);
    }
    if (m_Storage) { m_Storage->Apply(*Data); }
    return Data;
}

/**
 * @brief 请求加载区块
 *
 * 不等待生成或读盘。同一区块的并发请求共享一次加载结果。
 *
 * @param a_Chunk 目标区块坐标。
 * @param a_Wakeup 连接唤醒fd，可为空。异步加载成功或失败后通知仍存活的等待者。
 * @param a_Pool 执行地形生成和存档读取的共享线程池。
 * @param a_Mutex 世界锁，后台线程发布区块时也使用这把锁。
 * @param a_Age 世界 Tick 计数，用于刷新访问时间和安排加载后的物理模拟。
 *
 * @return 区块已驻留时返回已就绪的 shared_future；
 *         区块正在排队或加载时返回有效但尚未就绪的 shared_future；
 *         线程池拒绝任务时返回无效的 shared_future，调用方可稍后重试。
 *
 * @note 就绪后调用 get() 检查加载异常。成功只表示区块已发布，不包含快照，也不阻止回收。
 */
std::shared_future<void> ChunkManager::RequestLoad(ChunkCoordinates                               a_Chunk,
                                                   std::weak_ptr<BlockUpdateSubscription::Wakeup> a_Wakeup,
                                                   ThreadPool&                                    a_Pool,
                                                   std::mutex&                                    a_Mutex,
                                                   const std::atomic<std::uint64_t>&              a_Age) {
    // 区块已经加载到内存
    if (Contains(a_Chunk)) {
        Touch(a_Chunk, a_Age.load(std::memory_order_relaxed));

        // 创建一个已经完成的 future
        static const auto Ready = [] {
            std::promise<void> Done;
            Done.set_value();
            return Done.get_future().share();
        }();
        return Ready;
    }

    // 其他线程正在加载这个区块
    if (const auto It = m_Loading.find(a_Chunk); It != m_Loading.end()) {
        if (!a_Wakeup.expired()) { It->second->Waiters.insert(std::move(a_Wakeup)); }  // 加入唤醒fd
        return It->second->Ready;
    }

    // 没有其它区块加载，此时加入线程池
    const auto State = std::make_shared<LoadState>();
    if (!a_Wakeup.expired()) { State->Waiters.insert(std::move(a_Wakeup)); }

    m_Loading.emplace(a_Chunk, State);
    try {
        auto Job = a_Pool.Submit([this, a_Chunk, State, &a_Mutex, &a_Age] { LoadAndPublish(a_Chunk, State, a_Mutex, a_Age); });
        if (Job.valid()) { return State->Ready; }
    } catch (...) {
        m_Loading.erase(a_Chunk);
        throw;
    }
    m_Loading.erase(a_Chunk);
    return {};
}

// 构造新的区块并发布
// 同步访问与异步预取共用同一份加载状态。只有首次请求者负责准备和发布。
void ChunkManager::LoadAndPublish(ChunkCoordinates                  a_Chunk,
                                  const std::shared_ptr<LoadState>& a_State,
                                  std::mutex&                       a_Mutex,
                                  const std::atomic<std::uint64_t>& a_Age) {
    std::unique_lock Lock(a_Mutex, std::defer_lock);
    try {
        // 计算密集型可以交给多个线程并行处理
        auto Data = Prepare(a_Chunk);

        // 发布版本号，哈希表等临界变量需要保护
        Lock.lock();
        const auto Tick  = a_Age.load(std::memory_order_relaxed);
        Data->m_Revision = m_NextRevision++;
        m_Chunks.emplace(a_Chunk, CachedChunk{Data, Tick});
        m_OnLoaded(*Data, Tick);
        a_State->Done.set_value();
    } catch (...) {
        if (!Lock.owns_lock()) { Lock.lock(); }
        m_Chunks.erase(a_Chunk);
        if (m_Storage) { m_Storage->Forget(a_Chunk); }
        a_State->Done.set_exception(std::current_exception());
    }
    m_Loading.erase(a_Chunk);
    Lock.unlock();
    // 唤醒等待这个区块加载的其它线程
    for (const auto& Waiter : a_State->Waiters) {
        if (const auto Signal = Waiter.lock()) { Signal->Notify(); }
    }
}

/**
 * @brief 同步入口：确保指定区块已加载，并刷新其最后访问时间。
 * @param a_Chunk 目标区块坐标。
 * @param[in,out] a_Lock 调用方持有的世界锁，等待或加载时释放，返回或传播异常前重新获取。
 * @param a_Age 用于在访问或发布时读取最新世界 Tick。
 * @note 其他区块在此期间可能被回收，不得跨调用保留引用或迭代器。
 */
void ChunkManager::EnsureLoaded(ChunkCoordinates a_Chunk, std::unique_lock<std::mutex>& a_Lock, const std::atomic<std::uint64_t>& a_Age) {
    while (!Contains(a_Chunk)) {
        const auto It = m_Loading.find(a_Chunk);
        if (It != m_Loading.end()) {
            const auto State = It->second;
            a_Lock.unlock();
            State->Ready.wait();
            a_Lock.lock();
            State->Ready.get();
        } else {
            const auto State = std::make_shared<LoadState>();
            m_Loading.emplace(a_Chunk, State);
            a_Lock.unlock();
            LoadAndPublish(a_Chunk, State, *a_Lock.mutex(), a_Age);
            a_Lock.lock();
            State->Ready.get();
        }
    }
    Touch(a_Chunk, a_Age.load(std::memory_order_relaxed));
}

// 获取区块快照
// 调用方需要确保该区块已经读入内存中，后续修改不能影响已经发布的快照内容。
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
