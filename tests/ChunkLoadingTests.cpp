#include "Concurrency/ThreadPool.h"
#include "World/FlatWorld.h"
#include "World/Storage/ChunkStorage.h"
#include "World/World.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <semaphore>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;

void Require(bool a_Ok, const char* a_Message) {
    if (!a_Ok) { throw std::runtime_error(a_Message); }
}

void TestThreadPool() {
    std::binary_semaphore Started{0}, Resume{0};
    std::future<int> First, Queued;
    {
        ThreadPool Pool(1, 1);
        First = Pool.Submit([&](std::unique_ptr<int> Value) {
            Started.release();
            Require(Resume.try_acquire_for(3s), "Worker never released");
            return *Value;
        }, std::make_unique<int>(42));
        Require(Started.try_acquire_for(2s), "Worker did not start");
        Queued = Pool.Submit([]() -> int { throw std::invalid_argument("Task failure"); });
        Require(Queued.valid() && !Pool.Submit([] {}).valid(), "Queue should reject excess work");
        Resume.release();
    }
    Require(First.get() == 42, "Move-only task argument lost");
    try {
        (void)Queued.get();
    } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("Shutdown lost queued task or its exception");
}

struct Signal final : BlockUpdateSubscription::Wakeup {
    std::counting_semaphore<> Ready{0};
    void Notify() noexcept override { Ready.release(); }
};

void TestAsyncLoading() {
    std::binary_semaphore Started{0}, Resume{0};
    std::atomic_int Calls{0};
    World Test([&](ChunkData& Chunk) {
        if (Chunk.m_Coordinates.X == 0) {
            ++Calls;
            Started.release();
            Require(Resume.try_acquire_for(4s), "Parallel generation blocked");
        }
        FlatWorld::FillTerrain(Chunk);
    }, nullptr, SimulatorManager::Defaults(), SaveMode::Synchronous, {.Workers = 2, .ParallelGeneration = true});
    auto A = std::make_shared<Signal>(), B = std::make_shared<Signal>();
    auto First = Test.RequestChunk({}, A);
    Require(Started.try_acquire_for(2s), "Async load did not start");
    auto Same = Test.RequestChunk({}, B);
    Require(Same.wait_for(0s) == std::future_status::timeout && !Test.TryGetChunkSnapshot({}), "Premature publication");
    auto Reader = std::async(std::launch::async, [&] { return Test.GetChunkSnapshot({}); });
    auto Other = Test.RequestChunk({1, 0}, {});
    Require(Other.wait_for(2s) == std::future_status::ready, "Different chunks were serialized");
    Other.get();
    Require(Test.TryGetChunkSnapshot({1, 0}) && Test.GetStats().LoadingChunks == 1, "Unexpected load state");
    Resume.release();
    Require(A->Ready.try_acquire_for(2s) && B->Ready.try_acquire_for(2s), "Missing load notification");
    Require(First.wait_for(0s) == std::future_status::ready && Same.wait_for(0s) == std::future_status::ready, "Wake before publication");
    First.get();
    Same.get();
    BlockUpdateSubscription Observer(Test);
    const auto Snapshot = Test.TryGetChunkSnapshot({}, &Observer);
    Require(Snapshot && Reader.get() == Snapshot && Calls == 1, "Duplicate generation");
    Require(Test.SetBlock({0, 64, 0}, BlockType::Glass), "Write after publication failed");
    std::vector<BlockUpdateSubscription::Update> Updates;
    Require(Observer.TakePending(Updates) && Updates.size() == 1 && Snapshot->GetBlock(0, 64, 0) == BlockType::Air,
            "Lost subscription or snapshot");
}

void TestAsyncFailureAndCapacity() {
    std::binary_semaphore Started{0}, Resume{0};
    std::atomic_int Calls{0};
    World Test([&](ChunkData& Chunk) {
        if (Chunk.m_Coordinates.X == 0 && ++Calls == 1) {
            Started.release();
            Require(Resume.try_acquire_for(4s), "Timed out waiting for test");
            throw std::logic_error("Injected error");
        }
    }, nullptr, SimulatorManager::Defaults(), SaveMode::Synchronous, {.Workers = 1, .QueueCapacity = 1});
    auto Gone = std::make_shared<Signal>();
    std::weak_ptr<Signal> Weak = Gone;
    auto First = Test.RequestChunk({}, Gone);
    Require(Started.try_acquire_for(2s), "Missing worker");
    Gone.reset();
    Require(Weak.expired(), "Load retained disconnected session");
    auto Queued = Test.RequestChunk({1, 0}, {});
    Require(Queued.valid() && !Test.RequestChunk({2, 0}, {}).valid() && Test.GetStats().LoadingChunks == 2,
            "Rejected load leaked into active table");
    auto Active = std::make_shared<Signal>();
    auto Same = Test.RequestChunk({}, Active);
    Resume.release();
    Require(Active->Ready.try_acquire_for(2s), "Failure did not wake waiter");
    for (const auto& Result : {First, Same}) {
        bool Failed = false;
        try { Result.get(); } catch (const std::logic_error&) { Failed = true; }
        Require(Failed, "Lost failure");
    }
    Queued.get();
    Require(!Test.TryGetChunkSnapshot({}), "Failed chunk published");
    Test.RequestChunk({}, {}).get();
    Test.RequestChunk({2, 0}, {}).get();
    Require(Test.LoadedChunkCount() == 3 && Calls == 2, "Retry failed");
}

void TestShutdownDrainsLoads() {
    std::vector<std::shared_future<void>> Tasks;
    std::atomic_int Calls{0};
    {
        World Test([&](ChunkData&) { ++Calls; }, nullptr, SimulatorManager::Defaults(),
                   SaveMode::Synchronous, {.Workers = 4, .QueueCapacity = 256, .ParallelGeneration = true});
        for (int I = 0; I < 1024; ++I) { Tasks.push_back(Test.RequestChunk({I % 256, 0})); }
    }
    for (const auto& Task : Tasks) {
        Require(Task.valid() && Task.wait_for(0s) == std::future_status::ready, "Task did not drain on shutdown");
        Task.get();
    }
    Require(Calls == 256, "Repeated requests regenerated chunks");
}

void TestLazyStorage(const std::filesystem::path& a_Path) {
    using Edit = ChunkData::BlockEdit;
    constexpr ChunkCoordinates West{-1, 0};
    {
        ChunkStorage Writer(a_Path);
        Writer.SaveBlocks(West, std::array{Edit{15, 63, 0, BlockType::Air}});
    }
    {
        // 直接调用 SaveBlocks 也必须读取已有文件，不能丢失此前挖掉的方块。
        ChunkStorage Writer(a_Path);
        Writer.SaveBlocks(West, std::array{Edit{15, 64, 0, BlockType::Stone}});
    }
    const auto Broken = a_Path / "1_0.chunk";
    std::ofstream(Broken) << "invalid";
    auto Storage = std::make_unique<ChunkStorage>(a_Path);
    const auto& Cache = *Storage;
    World Test(FlatWorld::FillTerrain, std::move(Storage), SimulatorManager::Defaults(), SaveMode::Asynchronous);
    Require(Cache.CachedChunkCount() == 0, "Startup preloaded saves");
    const auto Old = Test.GetChunkSnapshot(West);
    Require(Old->GetBlock(15, 63, 0) == BlockType::Air && Old->GetBlock(15, 64, 0) == BlockType::Stone, "Missing edits");
    Require(Cache.CachedChunkCount() == 1, "Loaded an unrelated save");
    bool Failed = false;
    try {
        (void)Test.SetBlock({16, 64, 0}, BlockType::Dirt);
    } catch (const std::runtime_error&) { Failed = true; }
    std::string Contents;
    std::ifstream(Broken) >> Contents;
    Require(Failed && Contents == "invalid" && Test.LoadedChunkCount() == 1 && Cache.CachedChunkCount() == 1 &&
            Test.GetStats().DirtyChunks == 0, "Corrupt save was published or modified");
    std::ofstream(Broken) << "myServer-chunk-edits-v1 1 0 1\n32768 minecraft:glass\n";
    Require(Test.GetBlock(16, 64, 0) == BlockType::Glass, "Could not retry after repair");
    Require(Test.GetBlock(0, 63, 0) == BlockType::GrassBlock, "Missing save did not use terrain");
    Require(Test.SetBlock({-1, 64, 0}, BlockType::Dirt) && Test.Flush(), "Save failed");
    for (int I = 0; I < 600; ++I) { Test.Tick(); }
    Require(!Test.LoadedChunkCount() && !Cache.CachedChunkCount(), "Eviction retained storage records");
    Require(Test.GetBlock(-1, 64, 0) == BlockType::Dirt && Test.GetBlock(-1, 63, 0) == BlockType::Air &&
            Old->GetBlock(15, 64, 0) == BlockType::Stone, "Reload lost edits or changed the old snapshot");
}

// 故意挂起西侧区块的读取。其他区块和世界 Tick 必须继续运行。
struct SlowStorage final : IChunkStorage {
    mutable std::binary_semaphore Started{0}, Resume{0};
    mutable std::atomic_int Reads{0};
    void Apply(ChunkData& a_Chunk) const override {
        if (a_Chunk.m_Coordinates != ChunkCoordinates{-1, 0}) { return; }
        if (++Reads == 1) {
            Started.release();
            Require(Resume.try_acquire_for(4s), "Read held world lock");
        }
        a_Chunk.SetBlock(15, 64, 0, BlockType::Stone);
    }
    void SaveBlocks(ChunkCoordinates, std::span<const ChunkData::BlockEdit>) override {}
};

void TestConcurrentLoading() {
    auto Storage = std::make_unique<SlowStorage>();
    auto& Gate = *Storage;
    World Test(FlatWorld::FillTerrain, std::move(Storage), SimulatorManager::Defaults());
    auto Placement = std::async(std::launch::async, [&] {
        return Test.TryPlaceBlock({-1, 64, 0}, {0, 64, 0}, BlockType::Dirt);
    });
    Require(Gate.Started.try_acquire_for(2s), "Read did not start");
    auto Reader = std::async(std::launch::async, [&] { return Test.GetChunkSnapshot({-1, 0}); });
    auto Other = std::async(std::launch::async, [&] {
        for (int I = 0; I < 600; ++I) { Test.Tick(); }
        return Test.LoadedChunkCount() == 0 && Test.SetBlock({0, 64, 0}, BlockType::Glass);
    });
    const bool Progress = Other.wait_for(2s) == std::future_status::ready;
    Gate.Resume.release();
    Require(Progress && Other.get(), "Unrelated operations stalled during read");
    Require(!Placement.get() && Test.GetBlock(0, 64, 0) == BlockType::Glass, "Stale placement overwrote a concurrent edit");
    const auto Snapshot = Reader.get();
    Require(Gate.Reads == 1 && Snapshot == Test.GetChunkSnapshot({-1, 0}) &&
            Snapshot->GetBlock(15, 64, 0) == BlockType::Stone, "Duplicate read or partially published chunk");
}
}  // namespace

int main() {
    try {
        std::string Pattern = (std::filesystem::temp_directory_path() / "chunk-load-XXXXXX").string();
        Require(::mkdtemp(Pattern.data()), "Cannot create temporary directory");
        struct Temp {
            std::filesystem::path Path;
            ~Temp() { std::error_code Error; std::filesystem::remove_all(Path, Error); }
        } Directory{Pattern};
        TestLazyStorage(Directory.Path);
        TestConcurrentLoading();
        TestThreadPool();
        TestAsyncLoading();
        TestAsyncFailureAndCapacity();
        TestShutdownDrainsLoads();
    } catch (const std::exception& Error) {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
