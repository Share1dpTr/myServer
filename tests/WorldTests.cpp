#include "Game/GameLoop.h"
#include "Game/ServerMetrics.h"
#include "World/BlockUpdateSubscription.h"
#include "World/World.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>

namespace {

static_assert(std::is_same_v<World::ChunkSnapshot, std::shared_ptr<const ChunkData>>);

bool TestDropPickup() {
    PlayerRegistry Registry;
    CreativeHotbar First, Second;
    First.Items.fill({BlockType::Air, true});  // 未跟踪的物品不是空槽。
    First.Items[4] = {BlockType::Dirt, false, 63};
    if (!Registry.SpawnDrop({}, {BlockType::Dirt, false, 32}, 0)) { return false; }
    if (Registry.CollectNearby({}, First, 39) || Registry.CollectNearby({10, 0, 0}, First, 40)) { return false; }
    if (!Registry.CollectNearby({}, First, 40) || First.Items[4].Count != 64) { return false; }
    if (Registry.CollectNearby({}, First, 41)) { return false; }
    const auto Partial = Registry.SnapshotIfChanged(std::nullopt, 0);
    if (!Partial || Partial->Drops.size() != 1 || Partial->Drops.begin()->second.Stack.Count != 31) { return false; }
    Second.Items[8] = {BlockType::Dirt, false, 63};
    if (!Registry.CollectNearby({}, Second, 41)) { return false; }
    if (Second.Items[8].Count != 64 || Second.Items[0] != HotbarItem{BlockType::Dirt, false, 30}) { return false; }
    return !Registry.CollectNearby({}, First, 42) && Registry.SnapshotIfChanged(std::nullopt, 0)->Drops.empty();
}

bool TestServerMetrics() {
    using namespace std::chrono_literals;
    const ServerMetrics::Clock::time_point Start{};
    ServerMetrics Metrics(Start);
    Metrics.RecordJob();
    Metrics.RecordJob();

    // 每次错过一个调度点。99 次耗时 60 ms，最后一次 80 ms，P99 不应等于最大值。
    for (int I = 0; I < 99; ++I) {
        const auto Scheduled = Start + 50ms + I * 100ms;
        if (Metrics.RecordTick(Scheduled, Scheduled, Scheduled + 60ms, 1)) { return false; }
    }
    const auto First = Metrics.RecordTick(Start + 9950ms, Start + 9970ms, Start + 10050ms, 2);
    if (!First || First->Ticks != 100 || First->Seconds != 10.05 || First->Tps != 100 / 10.05 ||
        First->AverageMspt != 60.2 || First->P99Mspt != 60 || First->MaxMspt != 80 ||
        First->MaxStartDelayMs != 20 || First->SkippedTicks != 101 || First->CompletedJobs != 2) { return false; }

    // 第二个窗口只有一次长时间迟到的 Tick，不能沿用前一窗口的样本或计数。
    const auto Next = Metrics.RecordTick(Start + 10100ms, Start + 20049ms, Start + 20050ms, 199);
    return Next && Next->Seconds == 10 && Next->Ticks == 1 && Next->Tps == 0.1 && Next->AverageMspt == 1 &&
           Next->P99Mspt == 1 && Next->MaxMspt == 1 && Next->MaxStartDelayMs == 9949 &&
           Next->SkippedTicks == 199 && Next->CompletedJobs == 0;
}

bool TestWorldTicksWithoutPlayerCommands() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;

    const auto WorldUnderTest = std::make_shared<World>();
    GameLoop Loop(WorldUnderTest, std::make_shared<PlayerRegistry>());
    const auto Deadline = Clock::now() + 2s;
    while (WorldUnderTest->AgeInTicks() < 2 && Clock::now() < Deadline) {
        std::this_thread::sleep_for(5ms);
    }
    if (WorldUnderTest->AgeInTicks() < 2) {
        std::cerr << "Expected the game loop to tick the world without player commands\n";
        return false;
    }
    return true;
}

struct TestWakeup final : BlockUpdateSubscription::Wakeup {
    std::function<void()> OnNotify;
    void Notify() noexcept override { OnNotify(); }
};

void AdvanceTicks(World& a_World, int a_Count) {
    for (int I = 0; I < a_Count; ++I) { a_World.Tick(); }
}

bool TestInjectedWorldComponents() {
    struct Storage final : IChunkStorage {
        bool FailNextSave = true;
        void Apply(ChunkData& Chunk) const override { Chunk.SetBlock(0, 64, 0, BlockType::Dirt); }
        void SaveBlocks(ChunkCoordinates, std::span<const ChunkData::BlockEdit>) override {
            if (std::exchange(FailNextSave, false)) { throw std::system_error(std::make_error_code(std::errc::io_error)); }
        }
    };
    struct Probe final : IBlockSimulator {
        int Loads = 0, Changes = 0;
        bool Pinned = true;
        void OnChunkLoaded(const ChunkData& Chunk, std::uint64_t) override {
            // 模拟器必须看到地形和存档合并后的最终数据。
            if (Chunk.GetBlock(0, 64, 0) == BlockType::Dirt && Chunk.GetBlock(1, 64, 0) == BlockType::Stone) { ++Loads; }
        }
        void OnBlockChanged(const ChunkData& Chunk, const ChunkData::BlockEdit& Edit, std::uint64_t) override {
            if (Chunk.GetBlock(Edit.LocalX, Edit.Y, Edit.LocalZ) == Edit.Block) { ++Changes; }
        }
        void Tick(ISimulationContext&, std::uint64_t Tick) override { Pinned = Tick <= 600; }
        bool HasPendingTasks(ChunkCoordinates Chunk) const override { return Pinned && Chunk == ChunkCoordinates{0, 0}; }
        std::size_t PendingTaskCount() const override { return Pinned ? 1 : 0; }
    };
    SimulatorManager Simulators;
    auto TestSimulator = std::make_unique<Probe>();
    const auto& State = *TestSimulator;
    Simulators.Register(std::move(TestSimulator));
    World Test([](ChunkData& Chunk) { Chunk.FillLayer(64, BlockType::Stone); }, std::make_unique<Storage>(), std::move(Simulators));
    constexpr ChunkCoordinates Origin{0, 0};
    BlockUpdateSubscription Observer(Test);
    const auto Before = Test.GetChunkSnapshot(Origin, &Observer);
    std::vector<BlockUpdateSubscription::Update> Updates;
    if (Test.SetBlock({0, 64, 0}, BlockType::Air) || Test.GetChunkSnapshot(Origin) != Before ||
        State.Loads != 1 || State.Changes != 0 || !Observer.TakePending(Updates) || !Updates.empty()) { return false; }
    if (!Test.SetBlock({0, 64, 0}, BlockType::Air) || State.Changes != 1 || !Observer.TakePending(Updates) ||
        Updates.size() != 1 || Before->GetBlock(0, 64, 0) != BlockType::Dirt) { return false; }
    if (Test.GetStats().DirtyChunks != 0) { return false; }
    Observer.ForgetChunks(std::array{Origin});
    (void)Test.GetChunkSnapshot({1, 0});
    AdvanceTicks(Test, 600);
    if (Test.LoadedChunkCount() != 1 || Test.GetBlock(0, 64, 0) != BlockType::Air || State.Loads != 2) { return false; }
    // 上面的读取刷新了空闲时间；任务结束后不应永久阻止回收。
    AdvanceTicks(Test, 600);
    return Test.LoadedChunkCount() == 0;
}

bool TestGeneratedSandBudget() {
    // 模拟器既要处理存档里的沙子，也要处理地形生成器直接放置的沙子。
    World Test([](ChunkData& Chunk) {
        for (int I = 0; I < 33; ++I) { Chunk.SetBlock(I % 16, 65, I / 16, BlockType::Sand); }
    }, nullptr, SimulatorManager::Defaults());
    const auto CountFallen = [&] {
        int Count = 0;
        for (int I = 0; I < 33; ++I) { Count += Test.GetBlock(I % 16, 64, I / 16) == BlockType::Sand; }
        return Count;
    };
    if (CountFallen() != 0 || Test.GetStats().PendingSimulations != 33) { return false; }
    AdvanceTicks(Test, 3);
    if (CountFallen() != 0) { return false; }
    Test.Tick();
    if (CountFallen() != 32) { return false; }
    Test.Tick();
    const auto Stats = Test.GetStats();
    return CountFallen() == 33 && Stats.LoadedChunks == 1 && Stats.DirtyChunks == 1 && Stats.PendingSimulations == 33;
}

bool TestSnapshotLifetime() {
    constexpr ChunkCoordinates Coordinates{0, 0};
    World::ChunkSnapshot Snapshot;
    {
        World WorldUnderTest;
        Snapshot = WorldUnderTest.GetChunkSnapshot(Coordinates);
        const auto Revision = Snapshot->m_Revision;
        AdvanceTicks(WorldUnderTest, 600);
        if (WorldUnderTest.LoadedChunkCount() != 0) { return false; }
        const auto Reloaded = WorldUnderTest.GetChunkSnapshot(Coordinates);
        if (Reloaded == Snapshot || Reloaded->m_Revision == Revision) { return false; }
        if (!WorldUnderTest.SetBlock({0, 63, 0}, BlockType::Air)) { return false; }
    }
    // 世界已销毁，原快照仍可读；最后一个读者释放后旧版本应被销毁。
    if (Snapshot->GetBlock(0, 63, 0) != BlockType::GrassBlock) { return false; }
    const std::weak_ptr<const ChunkData> OldVersion = Snapshot;
    Snapshot.reset();
    return OldVersion.expired();
}

bool TestSnapshotDuringPlacement() {
    World WorldUnderTest;
    constexpr ChunkCoordinates West{-1, 0}, East{0, 0};
    constexpr BlockPosition Support{-1, 64, 0}, Target{0, 64, 0};
    if (!WorldUnderTest.SetBlock(Support, BlockType::Dirt)) { return false; }
    const auto SupportSnapshot = WorldUnderTest.GetChunkSnapshot(West);
    const auto Before = WorldUnderTest.GetChunkSnapshot(East);

    // 模拟连接线程在锁外计算高度图，同时游戏线程跨区块放置方块。
    bool Placed = false;
    std::jthread Writer([&] { Placed = WorldUnderTest.TryPlaceBlock(Support, Target, BlockType::Dirt); });
    const auto Heights = Before->GetSurfaceHeights();
    Writer.join();

    const auto After = WorldUnderTest.GetChunkSnapshot(East);
    return Placed && WorldUnderTest.GetChunkSnapshot(West) == SupportSnapshot && After != Before &&
           Before->GetBlock(0, 64, 0) == BlockType::Air && After->GetBlock(0, 64, 0) == BlockType::Dirt &&
           Heights[0] == 64 - ChunkData::MinY && After->GetSurfaceHeights()[0] == Heights[0] + 1;
}

bool TestSectionCopyOnWrite() {
    World WorldUnderTest;
    constexpr ChunkCoordinates Origin{0, 0};
    const auto Flat = WorldUnderTest.GetChunkSnapshot(Origin);
    for (std::size_t I = 0; I < ChunkData::SectionCount; ++I) {
        const auto& Section = Flat->GetSection(I);
        if (Section.DenseBlocks().size() != (I == 7 ? ChunkData::BlocksPerSection : 0)) { return false; }
    }
    if (!WorldUnderTest.SetBlock({0, 64, 0}, BlockType::Dirt)) { return false; }
    const auto Before = WorldUnderTest.GetChunkSnapshot(Origin);
    const auto Terrain = Before->GetSection(7).DenseBlocks().data();
    const auto Upper = Before->GetSection(8).DenseBlocks().data();
    if (!Terrain || !Upper || Terrain != Flat->GetSection(7).DenseBlocks().data()) { return false; }

    // 修改第 8 段时，第 7 段仍共享。之后不发布快照再修改第 7 段也必须保护旧版本。
    if (!WorldUnderTest.SetBlock({1, 64, 0}, BlockType::Stone)) { return false; }
    const auto After = WorldUnderTest.GetChunkSnapshot(Origin);
    if (After->GetSection(7).DenseBlocks().data() != Terrain || After->GetSection(8).DenseBlocks().data() == Upper ||
        Before->GetSection(8).NonAirCount() != 1 || After->GetSection(8).NonAirCount() != 2 ||
        Before->GetSurfaceHeights()[1] != 128 || After->GetSurfaceHeights()[1] != 129) { return false; }
    if (!WorldUnderTest.SetBlock({0, 64, 0}, BlockType::Air) || !WorldUnderTest.SetBlock({1, 64, 0}, BlockType::Air) ||
        !WorldUnderTest.SetBlock({0, 63, 0}, BlockType::Air)) { return false; }
    const auto Final = WorldUnderTest.GetChunkSnapshot(Origin);
    return Final->GetSection(8).IsUniform() && Final->GetSection(7).DenseBlocks().data() != Terrain &&
           Final->GetSurfaceHeights()[0] == 127 && After->GetBlock(0, 63, 0) == BlockType::GrassBlock &&
           After->GetBlock(0, 64, 0) == BlockType::Dirt && Flat->GetSection(8).IsUniform();
}

bool TestSandAcrossSections() {
    World WorldUnderTest;
    if (!WorldUnderTest.SetBlock({1, 80, 2}, BlockType::Sand)) { return false; }
    const auto Before = WorldUnderTest.GetChunkSnapshot({0, 0});
    AdvanceTicks(WorldUnderTest, 4);
    const auto After = WorldUnderTest.GetChunkSnapshot({0, 0});
    return Before->GetBlock(1, 80, 2) == BlockType::Sand && Before->GetSection(8).IsUniform() &&
           After->GetSection(9).IsUniform() && After->GetBlock(1, 79, 2) == BlockType::Sand &&
           After->GetSurfaceHeights()[33] == 80 - ChunkData::MinY && Before->GetSurfaceHeights()[33] == 81 - ChunkData::MinY;
}

bool TestIdleChunkEviction() {
    World WorldUnderTest;
    constexpr ChunkCoordinates Shared{0, 0}, ReadOnly{1, 0};
    BlockUpdateSubscription First(WorldUnderTest);
    {
        BlockUpdateSubscription Last(WorldUnderTest);
        (void)WorldUnderTest.GetChunkSnapshot(Shared, &First);
        (void)WorldUnderTest.GetChunkSnapshot(Shared, &Last);
        (void)WorldUnderTest.GetChunkSnapshot(ReadOnly);
        if (!WorldUnderTest.SetBlock({32, 64, 0}, BlockType::Dirt)) { return false; }

        AdvanceTicks(WorldUnderTest, 580);
        (void)WorldUnderTest.GetChunkSnapshot(ReadOnly);  // 读操作刷新空闲时间。
        First.ForgetChunks(std::array{Shared});
        AdvanceTicks(WorldUnderTest, 20);
        if (WorldUnderTest.LoadedChunkCount() != 3) { return false; }
        AdvanceTicks(WorldUnderTest, 580);
        if (WorldUnderTest.LoadedChunkCount() != 2) {
            std::cerr << "Expected only the idle, unmodified chunk to be evicted\n";
            return false;
        }
    }
    AdvanceTicks(WorldUnderTest, 599);
    if (WorldUnderTest.LoadedChunkCount() != 2) {
        std::cerr << "Eviction grace period must start when the last subscriber leaves\n";
        return false;
    }
    WorldUnderTest.Tick();
    return WorldUnderTest.LoadedChunkCount() == 1 && WorldUnderTest.GetBlock(32, 64, 0) == BlockType::Dirt;
}

bool TestSandUpdates() {
    World WorldUnderTest;
    constexpr BlockPosition Support{-1, 66, -17}, Sand{-1, 67, -17};
    if (!WorldUnderTest.SetBlock(Support, BlockType::Dirt) || !WorldUnderTest.TryPlaceBlock(Support, Sand, BlockType::Sand)) { return false; }
    AdvanceTicks(WorldUnderTest, 4);  // 有支撑，不应该下落。

    BlockUpdateSubscription Digger(WorldUnderTest);
    BlockUpdateSubscription Observer(WorldUnderTest);
    const auto Initial = WorldUnderTest.GetChunkSnapshot({-1, -2}, &Digger);
    if (WorldUnderTest.GetChunkSnapshot({-1, -2}, &Observer) != Initial) {
        std::cerr << "Two subscribers should share the same snapshot\n";
        return false;
    }
    if (!WorldUnderTest.SetBlock(Support, BlockType::Air, &Digger) || !WorldUnderTest.SetBlock(Support, BlockType::Dirt, &Digger) ||
        !WorldUnderTest.SetBlock(Support, BlockType::Air, &Digger)) { return false; }

    std::vector<BlockUpdateSubscription::Update> Updates;
    AdvanceTicks(WorldUnderTest, 3);
    if (!Observer.TakePending(Updates) || Updates.size() != 1 || WorldUnderTest.GetBlock(Sand.X, Sand.Y, Sand.Z) != BlockType::Sand) {
        std::cerr << "Sand moved before its fourth tick\n";
        return false;
    }
    const auto BeforeFall = WorldUnderTest.GetChunkSnapshot({-1, -2});
    WorldUnderTest.Tick();
    const auto AfterFall = WorldUnderTest.GetChunkSnapshot({-1, -2});
    if (BeforeFall == Initial || BeforeFall == AfterFall || Initial->GetBlock(15, 66, 15) != BlockType::Dirt ||
        BeforeFall->GetBlock(15, 66, 15) != BlockType::Air || BeforeFall->GetBlock(15, 67, 15) != BlockType::Sand ||
        AfterFall->GetBlock(15, 66, 15) != BlockType::Sand || AfterFall->GetBlock(15, 67, 15) != BlockType::Air) {
        std::cerr << "Sand movement must preserve both blocks in earlier snapshots\n";
        return false;
    }
    for (auto* Subscriber : {&Digger, &Observer}) {
        if (!Subscriber->TakePending(Updates) || Updates.size() != 2 || Updates[0].Position != Sand || Updates[1].Position != Support) {
            std::cerr << "One sand step must notify both subscribers of exactly two changed positions\n";
            return false;
        }
    }
    if (WorldUnderTest.GetBlock(Sand.X, Sand.Y, Sand.Z) != BlockType::Air ||
        WorldUnderTest.GetBlock(Support.X, Support.Y, Support.Z) != BlockType::Sand ||
        WorldUnderTest.GetBlock(Support.X, Support.Y - 1, Support.Z) != BlockType::Air) {
        std::cerr << "Sand did not move exactly one block despite repeated scheduling\n";
        return false;
    }
    AdvanceTicks(WorldUnderTest, 3);
    if (WorldUnderTest.GetBlock(Support.X, Support.Y, Support.Z) != BlockType::Sand) {
        std::cerr << "Sand did not wait four ticks between steps\n";
        return false;
    }
    WorldUnderTest.Tick();
    if (WorldUnderTest.GetBlock(Support.X, Support.Y - 1, Support.Z) != BlockType::Sand) { return false; }
    AdvanceTicks(WorldUnderTest, 4);
    return WorldUnderTest.GetBlock(Sand.X, 64, Sand.Z) == BlockType::Sand && WorldUnderTest.GetBlock(Sand.X, 65, Sand.Z) == BlockType::Air;
}

bool TestSandSaveAndRetry() {
    std::string Pattern = (std::filesystem::temp_directory_path() / "myserver-sand-XXXXXX").string();
    if (!mkdtemp(Pattern.data())) { return false; }
    struct TempWorld {
        std::filesystem::path Path;
        ~TempWorld() {
            std::error_code Error;
            std::filesystem::remove_all(Path, Error);
        }
    } Directory{Pattern};

    {
        World WorldUnderTest(Directory.Path);
        if (!WorldUnderTest.SetBlock({0, 67, 0}, BlockType::Sand)) { return false; }
        AdvanceTicks(WorldUnderTest, 4);  // 保存一次中途移动，随后重启。
    }
    {
        World WorldUnderTest(Directory.Path, SaveMode::Synchronous);  // 同步后端失败时仍应拒绝整批修改。
        if (WorldUnderTest.GetBlock(0, 67, 0) != BlockType::Air || WorldUnderTest.GetBlock(0, 66, 0) != BlockType::Sand) {
            std::cerr << "Sand and its former position were not saved together\n";
            return false;
        }
        const auto BlockedTempPath = Directory.Path / "0_0.chunk.tmp";
        const auto BeforeFailure = WorldUnderTest.GetChunkSnapshot({0, 0});
        const auto Revision = BeforeFailure->m_Revision;
        std::filesystem::create_directory(BlockedTempPath);
        AdvanceTicks(WorldUnderTest, 4);
        if (WorldUnderTest.GetChunkSnapshot({0, 0}) != BeforeFailure || BeforeFailure->m_Revision != Revision ||
            WorldUnderTest.GetBlock(0, 66, 0) != BlockType::Sand || WorldUnderTest.GetBlock(0, 65, 0) != BlockType::Air) {
            std::cerr << "Failed save partially moved sand\n";
            return false;
        }
        std::filesystem::remove(BlockedTempPath);
        AdvanceTicks(WorldUnderTest, 4);
        if (BeforeFailure->GetBlock(0, 66, 0) != BlockType::Sand || WorldUnderTest.GetBlock(0, 66, 0) != BlockType::Air ||
            WorldUnderTest.GetBlock(0, 65, 0) != BlockType::Sand) {
            std::cerr << "Loaded sand did not resume falling after a failed save\n";
            return false;
        }
        AdvanceTicks(WorldUnderTest, 4);
    }
    World Reloaded(Directory.Path);
    if (Reloaded.GetBlock(0, 65, 0) != BlockType::Air || Reloaded.GetBlock(0, 64, 0) != BlockType::Sand) { return false; }
    if (!Reloaded.SetBlock({16, 240, 0}, BlockType::Sand)) { return false; }
    AdvanceTicks(Reloaded, 600);
    if (Reloaded.LoadedChunkCount() != 1) {
        std::cerr << "Eviction must retain the chunk with a pending sand check, but not the settled one\n";
        return false;
    }
    AdvanceTicks(Reloaded, 119);
    if (!Reloaded.Flush()) { return false; }
    Reloaded.Tick();
    if (Reloaded.LoadedChunkCount() != 0) {
        std::cerr << "The chunk should be evicted after the sand settles\n";
        return false;
    }
    return Reloaded.GetBlock(16, 240, 0) == BlockType::Air && Reloaded.GetBlock(16, 64, 0) == BlockType::Sand &&
           Reloaded.GetBlock(0, 64, 0) == BlockType::Sand;
}

bool TestCoalescedUpdates() {
    World WorldUnderTest;
    int WakeCount = 0;
    auto Signal = std::make_shared<TestWakeup>();
    Signal->OnNotify = [&] { ++WakeCount; };
    BlockUpdateSubscription Observer(WorldUnderTest, Signal);
    BlockUpdateSubscription Source(WorldUnderTest);
    constexpr ChunkCoordinates West{-1, 0}, East{0, 0};
    constexpr BlockPosition Left{-1, 64, 2}, Right{15, 64, 2};  // 两个区块中相同的局部坐标
    for (const auto Chunk : {West, East}) {
        (void)WorldUnderTest.GetChunkSnapshot(Chunk, &Observer);
        (void)WorldUnderTest.GetChunkSnapshot(Chunk, &Source);
    }
    for (int I = 0; I < 5001; ++I) {
        if (!WorldUnderTest.SetBlock(Left, I % 2 == 0 ? BlockType::Dirt : BlockType::Air, &Source)) { return false; }
    }
    if (!WorldUnderTest.SetBlock(Right, BlockType::Dirt, &Source)) { return false; }
    std::vector<BlockUpdateSubscription::Update> Updates;
    if (WakeCount != 1 || !Source.TakePending(Updates) || !Updates.empty() || !Observer.TakePending(Updates) ||
        Updates.size() != 2 || Updates[0].Position != Left || Updates[1].Position != Right ||
        WorldUnderTest.GetBlock(Left.X, Left.Y, Left.Z) != BlockType::Dirt) {
        std::cerr << "Expected one wakeup and one authoritative position per changed block for the observer\n";
        return false;
    }

    if (!WorldUnderTest.SetBlock(Left, BlockType::Air, &Source) || !WorldUnderTest.SetBlock(Right, BlockType::Air, &Source)) { return false; }
    Observer.ForgetChunks(std::array{West});
    if (!WorldUnderTest.SetBlock(Left, BlockType::Dirt, &Source)) { return false; }
    const auto Snapshot = WorldUnderTest.GetChunkSnapshot(West, &Observer);
    if (Snapshot->GetBlock(15, 64, 2) != BlockType::Dirt || !WorldUnderTest.SetBlock(Left, BlockType::Air, &Source)) { return false; }
    if (WakeCount != 2 || !Observer.TakePending(Updates) || Updates.size() != 2 ||
        Updates[0].Position != Right || Updates[1].Position != Left) {
        std::cerr << "Forgetting and resubscribing did not reset the pending position for that chunk\n";
        return false;
    }
    return true;
}

bool TestPendingLimit() {
    World WorldUnderTest;
    BlockUpdateSubscription Observer(WorldUnderTest);
    (void)WorldUnderTest.GetChunkSnapshot({0, 0}, &Observer);
    std::vector<BlockUpdateSubscription::Update> Updates;
    // 同一段的 4096 个位置先全部写入，再全部清空。
    for (const auto Block : {BlockType::Dirt, BlockType::Air}) {
        for (int Y = 64; Y < 80; ++Y) {
            for (int Z = 0; Z < 16; ++Z) {
                for (int X = 0; X < 16; ++X) {
                    if (!WorldUnderTest.SetBlock({X, Y, Z}, Block)) { return false; }
                }
            }
        }
        if (Block == BlockType::Dirt) {
            if (!WorldUnderTest.SetBlock({0, 64, 0}, BlockType::GrassBlock) || !Observer.TakePending(Updates) || Updates.size() != 4096) {
                std::cerr << "A duplicate at capacity overflowed the queue\n";
                return false;
            }
        }
    }
    if (!WorldUnderTest.SetBlock({0, 80, 0}, BlockType::Dirt) || Observer.TakePending(Updates)) {
        std::cerr << "Expected overflow on the 4097th distinct pending position\n";
        return false;
    }
    return true;
}

bool TestDisconnectDuringWakeup() {
    World WorldUnderTest;
    std::unique_ptr<BlockUpdateSubscription> Observer;
    auto Signal = std::make_shared<TestWakeup>();
    const std::weak_ptr<TestWakeup> Lifetime = Signal;
    bool Woke = false;
    Signal->OnNotify = [&] {
        Observer.reset();  // 注销需要获取世界锁，正在执行的唤醒对象仍须存活。
        Woke = !Lifetime.expired();
    };
    Observer = std::make_unique<BlockUpdateSubscription>(WorldUnderTest, std::move(Signal));
    (void)WorldUnderTest.GetChunkSnapshot({0, 0}, Observer.get());
    return WorldUnderTest.SetBlock({0, 64, 0}, BlockType::Dirt) && Woke && Lifetime.expired();
}

}  // namespace

int main() {
    if (!TestServerMetrics()) { std::cerr << "Server metrics window failed\n"; return 1; }
    if (!TestInjectedWorldComponents()) { std::cerr << "World component integration failed\n"; return 1; }
    if (!TestGeneratedSandBudget()) { std::cerr << "Generated sand or tick budget failed\n"; return 1; }
    if (!TestSectionCopyOnWrite()) { std::cerr << "Section COW failed\n"; return 1; }
    if (!TestSandAcrossSections()) { std::cerr << "Cross-section sand movement failed\n"; return 1; }
    if (!TestSnapshotLifetime()) { std::cerr << "Snapshot lifetime failed\n"; return 1; }
    if (!TestSnapshotDuringPlacement()) { std::cerr << "Concurrent placement changed a shared snapshot\n"; return 1; }
    if (!TestDropPickup()) { std::cerr << "Drop pickup failed\n"; return 1; }
    World WorldUnderTest;

    // 世界坐标 (-1, 63, -17) 位于区块 (-1, -2) 的本地列 (15, 15)。
    constexpr ChunkCoordinates Coordinates{-1, -2};

    const auto Before = WorldUnderTest.GetChunkSnapshot(Coordinates);
    const auto Revision = Before->m_Revision;
    if (!Revision || Before != WorldUnderTest.GetChunkSnapshot(Coordinates) ||
        Revision == WorldUnderTest.GetChunkSnapshot({0, 0})->m_Revision) {
        std::cerr << "Unchanged chunks must share snapshots with distinct revisions per chunk\n";
        return 1;
    }
    if ((Before->m_Coordinates != Coordinates) || (Before->GetBlock(15, 63, 15) != BlockType::GrassBlock) ||
        (WorldUnderTest.GetBlock(-1, 62, -17) != BlockType::Dirt) || (WorldUnderTest.GetBlock(-1, 64, -17) != BlockType::Air)) {
        std::cerr << "Unexpected flat terrain at negative coordinates\n";
        return 1;
    }

    if (!WorldUnderTest.SetBlock({-1, 63, -17}, BlockType::GrassBlock) ||
        WorldUnderTest.TryPlaceBlock({-1, 62, -17}, {-1, 63, -17}, BlockType::Dirt) ||
        WorldUnderTest.GetChunkSnapshot(Coordinates) != Before || Before->m_Revision != Revision) {
        std::cerr << "No-op and rejected edits must not replace the snapshot\n";
        return 1;
    }
    if (!WorldUnderTest.SetBlock({-1, 63, -17}, BlockType::Air) || (WorldUnderTest.GetBlock(-1, 63, -17) != BlockType::Air) ||
        (WorldUnderTest.GetBlock(-2, 63, -17) != BlockType::GrassBlock) || (WorldUnderTest.GetBlock(-1, 63, -16) != BlockType::GrassBlock)) {
        std::cerr << "Block write did not stay at the requested position\n";
        return 1;
    }

    const auto After = WorldUnderTest.GetChunkSnapshot(Coordinates);
    if (After == Before || After->m_Revision == Revision || Before->m_Revision != Revision ||
        After->GetBlock(15, 63, 15) != BlockType::Air || Before->GetBlock(15, 63, 15) != BlockType::GrassBlock) {
        std::cerr << "Chunk snapshots did not preserve their captured state\n";
        return 1;
    }

    constexpr auto LowestY  = ChunkData::MinY;
    constexpr auto HighestY = LowestY + static_cast<std::int32_t>(ChunkData::Height) - 1;
    if (!WorldUnderTest.SetBlock({-1, LowestY, -17}, BlockType::Dirt) || !WorldUnderTest.SetBlock({-1, HighestY, -17}, BlockType::Dirt) ||
        (WorldUnderTest.GetBlock(-1, LowestY, -17) != BlockType::Dirt) || (WorldUnderTest.GetBlock(-1, HighestY, -17) != BlockType::Dirt) ||
        WorldUnderTest.GetBlock(-1, std::numeric_limits<std::int32_t>::min(), -17).has_value() ||
        WorldUnderTest.SetBlock({-1, HighestY + 1, -17}, BlockType::Dirt)) {
        std::cerr << "Unexpected behavior at the world height limits\n";
        return 1;
    }
    return TestCoalescedUpdates() && TestPendingLimit() && TestDisconnectDuringWakeup() && TestWorldTicksWithoutPlayerCommands() &&
                   TestSandUpdates() && TestSandSaveAndRetry() && TestIdleChunkEviction() ? 0 : 1;
}
