#include "World/BlockUpdateSubscription.h"
#include "World/World.h"

#include <array>
#include <functional>
#include <iostream>
#include <limits>

namespace {

struct TestWakeup final : BlockUpdateSubscription::Wakeup {
    std::function<void()> OnNotify;
    void Notify() noexcept override { OnNotify(); }
};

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
    if (Snapshot.GetBlock(15, 64, 2) != BlockType::Dirt || !WorldUnderTest.SetBlock(Left, BlockType::Air, &Source)) { return false; }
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
    World WorldUnderTest;

    // 世界坐标 (-1, 63, -17) 位于区块 (-1, -2) 的本地列 (15, 15)。
    constexpr ChunkCoordinates Coordinates{-1, -2};

    const auto Before = WorldUnderTest.GetChunkSnapshot(Coordinates);
    if ((Before.m_Coordinates != Coordinates) || (Before.GetBlock(15, 63, 15) != BlockType::GrassBlock) ||
        (WorldUnderTest.GetBlock(-1, 62, -17) != BlockType::Dirt) || (WorldUnderTest.GetBlock(-1, 64, -17) != BlockType::Air)) {
        std::cerr << "Unexpected flat terrain at negative coordinates\n";
        return 1;
    }

    if (!WorldUnderTest.SetBlock({-1, 63, -17}, BlockType::Air) || (WorldUnderTest.GetBlock(-1, 63, -17) != BlockType::Air) ||
        (WorldUnderTest.GetBlock(-2, 63, -17) != BlockType::GrassBlock) || (WorldUnderTest.GetBlock(-1, 63, -16) != BlockType::GrassBlock)) {
        std::cerr << "Block write did not stay at the requested position\n";
        return 1;
    }

    const auto After = WorldUnderTest.GetChunkSnapshot(Coordinates);
    if ((After.GetBlock(15, 63, 15) != BlockType::Air) || (Before.GetBlock(15, 63, 15) != BlockType::GrassBlock)) {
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
    return TestCoalescedUpdates() && TestPendingLimit() && TestDisconnectDuringWakeup() ? 0 : 1;
}
