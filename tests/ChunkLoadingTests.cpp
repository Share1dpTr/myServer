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
    } catch (const std::exception& Error) {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
