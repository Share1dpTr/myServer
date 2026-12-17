#include "World/FlatWorld.h"
#include "World/World.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <semaphore>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Edit = ChunkData::BlockEdit;

void Require(bool a_Condition, const char* a_Message) {
    if (!a_Condition) { throw std::runtime_error(a_Message); }
}

// 阻塞前两次写入，确定性地覆盖写盘过程中再次修改和回收区块的路径。
struct PausedStorage final : IChunkStorage {
    std::binary_semaphore Started{0}, Resume{0};
    ChunkData Stored{{0, 0}};
    int Calls = 0;
    bool FailFirst = false;
    void Apply(ChunkData&) const override {}
    void SaveBlocks(ChunkCoordinates, std::span<const Edit> a_Edits) override {
        if (++Calls <= 2) {
            Started.release();
            if (!Resume.try_acquire_for(3s)) { throw std::runtime_error("Timed out waiting for test"); }
        }
        if (Calls == 1 && FailFirst) { throw std::runtime_error("Injected failure"); }
        for (const auto& E : a_Edits) { Stored.SetBlock(E.LocalX, E.Y, E.LocalZ, E.Block); }
    }
};

void TestInFlight(bool a_FailFirst) {
    auto Backend = std::make_unique<PausedStorage>();
    auto& Probe = *Backend;
    Probe.FailFirst = a_FailFirst;
    World Test(FlatWorld::FillTerrain, std::move(Backend), SimulatorManager::Defaults(), SaveMode::Asynchronous);
    Require(Test.SetBlock({0, 64, 0}, BlockType::Dirt), "First edit rejected");
    Require(Probe.Started.try_acquire_for(2s), "No background save");
    const auto Before = Test.GetChunkSnapshot({0, 0});
    Require(Test.SetBlock({0, 64, 0}, BlockType::Stone) && Test.SetBlock({1, 64, 0}, BlockType::Glass) &&
            Test.SetBlock({1, 64, 0}, BlockType::Dirt), "Edit blocked or rejected");
    Require(Before->GetBlock(0, 64, 0) == BlockType::Dirt && Test.GetBlock(0, 64, 0) == BlockType::Stone, "Broken COW");
    Require(Test.GetStats().Saves.PendingEdits == 3, "Edits did not coalesce");
    for (int I = 0; I < 600; ++I) { Test.Tick(); }
    Require(Test.LoadedChunkCount() == 1, "Evicted dirty chunk");
    Probe.Resume.release();
    Require(Probe.Started.try_acquire_for(3s), "New version or retry not scheduled");
    const auto Stats = Test.GetStats();
    Require(Stats.DirtyChunks == 1 && Stats.Saves.PendingEdits == 2 && Stats.Saves.Failures == unsigned(a_FailFirst),
            "Old completion cleared a newer edit");
    Probe.Resume.release();
    Require(Test.Flush() && Test.GetStats().DirtyChunks == 0, "Flush failed");
    Require(Probe.Calls == 2 && Probe.Stored.GetBlock(0, 64, 0) == BlockType::Stone &&
            Probe.Stored.GetBlock(1, 64, 0) == BlockType::Dirt, "Wrong persisted version");
    for (int I = 0; I < 20; ++I) { Test.Tick(); }
    Require(Test.LoadedChunkCount() == 0, "Clean chunk pinned");
}

void TestBackpressure() {
    PausedStorage Backend;
    ChunkSaveQueue Queue(Backend, 1, 2);
    const std::array First{Edit{0, 64, 0, BlockType::Dirt}};
    const std::array Pair{Edit{1, 64, 0, BlockType::Glass}, Edit{2, 64, 0, BlockType::Stone}};
    Require(Queue.Enqueue({}, 1, First) && Backend.Started.try_acquire_for(2s), "No write in flight");
    Require(!Queue.Enqueue({1, 0}, 2, First) && !Queue.Enqueue({}, 2, Pair), "Queue exceeded capacity");
    Require(Queue.Enqueue({}, 2, First) && Queue.Enqueue({}, 3, First), "Cannot replace existing edit at capacity");
    Require(!Queue.Enqueue({}, 3, First), "Accepted stale revision");
    Backend.Resume.release();
    Require(Backend.Started.try_acquire_for(2s), "Missing second batch");
    Backend.Resume.release();
    Require(Queue.Flush() && Queue.GetStats().Rejected == 3 && Backend.Calls == 2 &&
            Backend.Stored.GetBlock(1, 64, 0) == BlockType::Air, "Rejected batch was partially saved");
}

void TestDiskFailure() {
    std::string Pattern = (std::filesystem::temp_directory_path() / "async-storage-XXXXXX").string();
    Require(::mkdtemp(Pattern.data()), "Cannot create temporary directory");
    struct Temp {
        std::filesystem::path Path;
        ~Temp() { std::error_code Error; std::filesystem::remove_all(Path, Error); }
    } Directory{Pattern};
    {
        World Test(Directory.Path);
        const auto Blocked = Directory.Path / "0_0.chunk.tmp";
        std::filesystem::create_directory(Blocked);
        Require(Test.SetBlock({0, 64, 0}, BlockType::Stone) && Test.SetBlock({1, 64, 0}, BlockType::Glass), "Edit rejected");
        Require(!Test.Flush() && Test.GetStats().DirtyChunks == 1, "Failed write reported success");
        Require(Test.SetBlock({0, 64, 0}, BlockType::Air), "New edit rejected after failure");
        std::filesystem::remove(Blocked);
        Require(Test.Flush() && Test.GetStats().Saves.PendingEdits == 0, "Retry failed");
        Require(Test.SetBlock({-1, 64, 0}, BlockType::Stone), "Final edit rejected");
    }
    World Reloaded(Directory.Path);
    Require(Reloaded.GetBlock(0, 64, 0) == BlockType::Air && Reloaded.GetBlock(1, 64, 0) == BlockType::Glass &&
            Reloaded.GetBlock(-1, 64, 0) == BlockType::Stone, "Retry or destructor lost edits");
}
}  // namespace

int main() {
    try {
        TestInFlight(false);
        TestInFlight(true);
        TestBackpressure();
        TestDiskFailure();
    } catch (const std::exception& Error) {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
