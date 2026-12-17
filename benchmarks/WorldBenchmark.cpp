#include "World/FlatWorld.h"
#include "World/Storage/ChunkStorage.h"
#include "World/World.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Microseconds = std::chrono::duration<double, std::micro>;
constexpr int Width = ChunkCoordinates::Width;
constexpr int Columns = Width * Width;
constexpr int Ground = FlatWorld::SpawnY;
constexpr int FallHeight = 8;

void Check(bool a_Ok, const char* a_Message) {
    if (!a_Ok) { throw std::runtime_error(a_Message); }
}

struct Options {
    int Writes = 10000;
    int Sand   = 1000;
    int Chunks = 1000;
};

Options ParseOptions(int a_Argc, char** a_Argv) {
    Options Result;
    for (int I = 1; I < a_Argc; I += 2) {
        const std::string_view Key = a_Argv[I];
        Check(I + 1 < a_Argc, "Missing workload size");
        const std::string_view Text = a_Argv[I + 1];
        int Count = 0;
        const auto [End, Error] = std::from_chars(Text.data(), Text.data() + Text.size(), Count);
        Check(Error == std::errc{} && End == Text.data() + Text.size() && Count > 0, "Expected a positive integer");
        if (Key == "--writes") {
            Check(ChunkData::IsValidY(Ground + (Count - 1) / Columns), "Writes exceed available positions in one chunk");
            Result.Writes = Count;
        } else if (Key == "--sand") {
            Check(Count <= 100000, "Maximum sand count: 100000");
            Result.Sand = Count;
        } else if (Key == "--chunks") {
            Check(Count <= 20000, "Maximum chunk count: 20000");
            Result.Chunks = Count;
        } else {
            throw std::runtime_error("Unknown option");
        }
    }
    return Result;
}

// 在当前文件系统上独占创建临时目录，绝不打开现有世界。
struct ScratchDirectory {
    char Path[sizeof("world-bench-XXXXXX")] = "world-bench-XXXXXX";
    ScratchDirectory() {
        if (!::mkdtemp(Path)) { throw std::system_error(errno, std::generic_category(), "mkdtemp"); }
    }
    ScratchDirectory(const ScratchDirectory&) = delete;
    ScratchDirectory& operator=(const ScratchDirectory&) = delete;
    ~ScratchDirectory() {
        std::error_code Error;
        std::filesystem::remove_all(Path, Error);
        if (Error) { std::cerr << "Could not clean " << Path << ": " << Error.message() << '\n'; }
    }
};

struct SaveStats {
    std::size_t Calls = 0;
    Clock::duration Elapsed{};
};

// 只在基准程序中计时，不修改实际存档路径或服务器热路径。
class TimedStorage final : public IChunkStorage {
   public:
    TimedStorage(const std::filesystem::path& a_Path, SaveStats& a_Stats) : m_Backend(a_Path), m_Stats(a_Stats) {}
    void Apply(ChunkData& a_Chunk) const override { m_Backend.Apply(a_Chunk); }
    void Forget(ChunkCoordinates a_Chunk) noexcept override { m_Backend.Forget(a_Chunk); }
    void SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) override {
        const auto Start = Clock::now();
        m_Backend.SaveBlocks(a_Chunk, a_Edits);
        m_Stats.Elapsed += Clock::now() - Start;
        ++m_Stats.Calls;
    }

   private:
    ChunkStorage m_Backend;
    SaveStats& m_Stats;
};

struct Samples {
    std::vector<double> Times;
    SaveStats Saves;
    double FlushMs = 0;
    double WallMs = 0;
    std::size_t Pending = 0;

    void Finish(World& a_World, Clock::time_point a_Start) {
        Pending = a_World.GetStats().Saves.PendingChunks;
        const auto BeginFlush = Clock::now();
        Check(a_World.Flush(), "Failed to drain saves");
        const auto End = Clock::now();
        FlushMs = Microseconds(End - BeginFlush).count() / 1000;
        WallMs = Microseconds(End - a_Start).count() / 1000;
        const auto Stats = a_World.GetStats().Saves;
        Check(!Stats.PendingChunks && !Stats.PendingEdits && !Stats.Failures && !Stats.Rejected, "Incomplete or failed save");
    }

    template <typename Operation>
    void Measure(Operation a_Operation) {
        const auto Start = Clock::now();
        a_Operation();
        const auto End = Clock::now();
        Times.push_back(Microseconds(End - Start).count());
    }

    void Print(std::string_view a_Name, int a_Size, std::string_view a_Unit) {
        Check(!Times.empty(), "No samples");
        const auto Count = Times.size();
        const auto Sum = std::accumulate(Times.begin(), Times.end(), 0.0);
        std::ranges::sort(Times);
        const auto OverBudget = Times.end() - std::upper_bound(Times.begin(), Times.end(), 50000.0);
        std::cout << a_Name << ',' << a_Size << ',' << a_Unit << ',' << Count << ',' << Sum / 1000 << ',' << Sum / Count
                  << ',' << Times[Count - Count / 100 - 1] << ',' << Times.back() << ',' << (Sum ? Count * 1e6 / Sum : 0)
                  << ',' << OverBudget << ',' << Saves.Calls << ',' << Microseconds(Saves.Elapsed).count() / 1000
                  << ',' << Pending << ',' << FlushMs << ',' << WallMs << std::endl;
    }
};

BlockPosition WritePosition(int a_Index) {
    return {a_Index % Width, Ground + a_Index / Columns, a_Index / Width % Width};
}

void VerifyWrites(World& a_World, int a_Count) {
    for (int I = 0; I < a_Count; ++I) {
        const auto P = WritePosition(I);
        Check(a_World.GetBlock(P.X, P.Y, P.Z) == BlockType::Stone, "Missing block after write");
    }
}

enum class WriteMode { Memory, Snapshot, Disk, Async };

void RunWrites(int a_Count, WriteMode a_Mode) {
    ScratchDirectory Directory;
    Samples Data;
    const bool Async = a_Mode == WriteMode::Async;
    const bool Disk = a_Mode == WriteMode::Disk || Async;
    const bool Cow = a_Mode == WriteMode::Snapshot;
    {
        World Test(FlatWorld::FillTerrain, Disk ? std::make_unique<TimedStorage>(Directory.Path, Data.Saves) : nullptr,
                   SimulatorManager::Defaults(), Async ? SaveMode::Asynchronous : SaveMode::Synchronous);
        // 预加载但不发布快照；COW 组每次写入前都持有当前版本。
        Check(Test.GetBlock(0, Ground, 0) == BlockType::Air, "Expected empty terrain");
        const auto Start = Clock::now();
        for (int I = 0; I < a_Count; ++I) {
            const auto P = WritePosition(I);
            const auto Before = Cow ? Test.GetChunkSnapshot({0, 0}) : nullptr;
            bool Written = false;
            Data.Measure([&] { Written = Test.SetBlock(P, BlockType::Stone); });
            Check(Written, "Block write failed");
            if (Before) { Check(Before->GetBlock(P.X, P.Y, P.Z) == BlockType::Air, "Snapshot modified by write"); }
        }
        Data.Finish(Test, Start);
        VerifyWrites(Test, a_Count);
    }
    if (Disk) {
        World Reloaded(Directory.Path);
        VerifyWrites(Reloaded, a_Count);
    }
    Data.Print(Async ? "write_async" : Disk ? "write_disk" : Cow ? "write_cow" : "write_memory", a_Count, "write");
}

void VerifySand(World& a_World, int a_Count) {
    for (int I = 0; I < a_Count; ++I) {
        const int X = I / Width, Z = I % Width;
        Check(a_World.GetBlock(X, Ground, Z) == BlockType::Sand, "Sand did not land");
        for (int Y = Ground + 1; Y <= Ground + FallHeight; ++Y) {
            Check(a_World.GetBlock(X, Y, Z) == BlockType::Air, "Sand left a duplicate");
        }
    }
}

void RunSand(int a_Count, WriteMode a_Mode) {
    const bool Async = a_Mode == WriteMode::Async;
    const bool Disk = a_Mode == WriteMode::Disk || Async;
    ScratchDirectory Directory;
    Samples Data;
    // 每列一块沙子；通过地形生成器布置，排除逐块放置和初始存档的开销。
    const auto Generate = [a_Count](ChunkData& Chunk) {
        FlatWorld::FillTerrain(Chunk);
        const int Remaining = a_Count - Chunk.m_Coordinates.X * Columns;
        for (int I = 0; I < std::min(Columns, Remaining); ++I) {
            Chunk.SetBlock(I / Width, Ground + FallHeight, I % Width, BlockType::Sand);
        }
    };
    {
        World Test(Generate, Disk ? std::make_unique<TimedStorage>(Directory.Path, Data.Saves) : nullptr,
                   SimulatorManager::Defaults(), Async ? SaveMode::Asynchronous : SaveMode::Synchronous);
        for (int I = 0; I < a_Count; I += Columns) { (void)Test.GetBlock(I / Width, Ground, 0); }
        Check(Test.GetStats().PendingSimulations == static_cast<std::size_t>(a_Count), "Missing sand tasks");
        const auto Start = Clock::now();
        while (Test.GetStats().PendingSimulations != 0) {
            Check(Test.AgeInTicks() < 100 + 2ULL * a_Count, "Sand simulation did not drain");
            Data.Measure([&] { Test.Tick(); });
        }
        Data.Finish(Test, Start);
        VerifySand(Test, a_Count);
    }
    if (Disk) {
        World Reloaded(Generate, std::make_unique<ChunkStorage>(Directory.Path), SimulatorManager::Defaults());
        VerifySand(Reloaded, a_Count);
    }
    Data.Print(Async ? "sand_async" : Disk ? "sand_disk" : "sand_memory", a_Count, "tick");
}

void RunChunks(int a_Count) {
    World Test;
    Samples Load, Eviction;
    const auto Start = Clock::now();
    for (int I = 0; I < a_Count; ++I) {
        Load.Measure([&] { (void)Test.GetChunkSnapshot({I, 0}); });
    }
    Load.Finish(Test, Start);
    const auto Count = static_cast<std::size_t>(a_Count);
    Check(Test.LoadedChunkCount() == Count, "Incomplete chunk load");
    Load.Print("chunk_load", a_Count, "chunk");
    // 只测真正触发回收的那一刻，不让 599 个空闲 Tick 稀释耗时。
    for (int I = 0; I < 599; ++I) { Test.Tick(); }
    Check(Test.LoadedChunkCount() == Count, "Premature chunk eviction");
    const auto EvictionStart = Clock::now();
    Eviction.Measure([&] { Test.Tick(); });
    Eviction.Finish(Test, EvictionStart);
    Check(Test.LoadedChunkCount() == 0, "Idle chunks still resident");
    Eviction.Print("chunk_eviction", a_Count, "batch");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const auto Settings = ParseOptions(argc, argv);
        std::cerr << "WorldBenchmark build=" << BENCHMARK_CONFIG << " fall_height=" << FallHeight << '\n';
        std::cout << std::fixed << std::setprecision(3)
                  << "scenario,size,unit,samples,total_ms,avg_us,p99_us,max_us,ops_per_s,over_50ms,save_calls,save_ms,"
                     "pending_before_flush,flush_ms,wall_ms\n";
        RunWrites(Settings.Writes, WriteMode::Memory);
        RunWrites(Settings.Writes, WriteMode::Snapshot);
        RunWrites(Settings.Writes, WriteMode::Disk);
        RunWrites(Settings.Writes, WriteMode::Async);
        RunSand(Settings.Sand, WriteMode::Memory);
        RunSand(Settings.Sand, WriteMode::Disk);
        RunSand(Settings.Sand, WriteMode::Async);
        RunChunks(Settings.Chunks);
    } catch (const std::exception& Error) {
        std::cerr << "WorldBenchmark: " << Error.what() << "\nUsage: WorldBenchmark [--writes N] [--sand N] [--chunks N]\n";
        return 1;
    }
}
