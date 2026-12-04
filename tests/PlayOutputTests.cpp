#include "Protocol/PacketWriter.h"
#include "Session/ChunkBatchScheduler.h"
#include "Session/PlayOutbox.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

namespace {

bool TestPartialWrites(int a_Writer, int a_Reader) {
    // 让套接字在写完第一个数据包之前产生背压，不依赖定时或线程调度。
    const int BufferSize = 4096;
    if (setsockopt(a_Writer, SOL_SOCKET, SO_SNDBUF, &BufferSize, sizeof(BufferSize)) != 0) { return false; }

    PlayOutbox Outbox;
    const std::vector<std::uint8_t> Payload(128 * 1024, 0xab);
    const std::array<std::uint8_t, 2> Tail{0x12, 0x34};
    std::vector<int> Completed;
    if (!Outbox.Enqueue(Payload, [&] { Completed.push_back(1); }) ||
        !Outbox.Enqueue(Tail, [&] { Completed.push_back(2); })) {
        return false;
    }
    const std::vector<std::uint8_t> Oversized(2 * 1024 * 1024, 0);
    if (Outbox.Enqueue(Oversized) || !Outbox.Flush(a_Writer) || Outbox.Empty() || !Completed.empty()) { return false; }
    if (!Outbox.Flush(a_Writer) || Outbox.Empty() || !Completed.empty()) { return false; }

    std::vector<std::uint8_t> Received;
    std::array<std::uint8_t, 8192> Buffer{};
    for (int Round = 0; Round < 128; ++Round) {
        while (true) {
            const auto Count = recv(a_Reader, Buffer.data(), Buffer.size(), MSG_DONTWAIT);
            if (Count > 0) {
                Received.insert(Received.end(), Buffer.begin(), Buffer.begin() + Count);
                continue;
            }
            if (Count < 0 && errno == EINTR) { continue; }
            if (Count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { break; }
            return false;
        }
        if (Outbox.Empty()) { break; }
        if (!Outbox.Flush(a_Writer)) { return false; }
    }

    auto Expected = PacketWriter::Frame(Payload);
    const auto TailFrame = PacketWriter::Frame(Tail);
    Expected.insert(Expected.end(), TailFrame.begin(), TailFrame.end());
    return Received == Expected && Completed == std::vector<int>{1, 2} &&
           Outbox.Empty() && Outbox.Deadline() == PlayOutbox::Clock::time_point::max();
}

bool TestChunkAcknowledgmentStartsAfterWrite() {
    using Clock = ChunkBatchScheduler::Clock;
    using namespace std::chrono_literals;

    ChunkBatchScheduler Scheduler;
    const Clock::time_point StartedAt{};
    Scheduler.SetPendingChunks({{0, 0}});
    if (Scheduler.DueBatch(StartedAt).size() != 1) { return false; }
    Scheduler.BeginBatch(1, StartedAt);

    // 模拟批次尚未写完时客户端移动，新的视野已经重建待发队列。
    Scheduler.SetPendingChunks({{1, 0}, {2, 0}});
    Scheduler.Acknowledge(0.01f);
    if (Scheduler.AcknowledgmentDeadline() != Clock::time_point::max() ||
        !Scheduler.DueBatch(StartedAt + 5s).empty()) {
        return false;
    }

    Scheduler.FinishBatch(StartedAt + 5s);
    if (Scheduler.AcknowledgmentDeadline() != StartedAt + 35s ||
        !Scheduler.DueBatch(StartedAt + 5s).empty()) {
        return false;
    }
    Scheduler.Acknowledge(2.0f);
    return Scheduler.AcknowledgmentDeadline() == Clock::time_point::max() &&
           Scheduler.DueBatch(StartedAt + 5s).size() == 2;
}

}  // namespace

int main() {
    int Sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, Sockets) != 0) { return 1; }
    const auto PartialWritesPass = TestPartialWrites(Sockets[0], Sockets[1]);
    close(Sockets[0]);
    close(Sockets[1]);

    if (!PartialWritesPass) { std::cerr << "Play outbox failed to resume partial writes in order\n"; }
    const auto ChunkDeadlinePass = TestChunkAcknowledgmentStartsAfterWrite();
    if (!ChunkDeadlinePass) { std::cerr << "Chunk acknowledgment deadline did not start after writing\n"; }
    return PartialWritesPass && ChunkDeadlinePass ? 0 : 1;
}
