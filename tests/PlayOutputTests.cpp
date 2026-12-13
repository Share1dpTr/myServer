#include "Protocol/PacketReader.h"
#include "Protocol/PacketWriter.h"
#include "Session/ChunkBatchScheduler.h"
#include "Session/PlayOutbox.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

namespace {

bool TestCompression(int a_Writer, int a_Reader) {
    constexpr PacketFraming Framing{256};
    PacketReader Reader(Framing);
    const auto ReadFrame = [&](const std::vector<std::uint8_t>& Bytes, bool ExpectValid) {
        if (send(a_Writer, Bytes.data(), Bytes.size(), MSG_DONTWAIT) != static_cast<ssize_t>(Bytes.size())) { return false; }
        PacketReader::Result Result;
        do { Result = Reader.Read(a_Reader, MSG_DONTWAIT); } while (Result == PacketReader::Result::Progress);
        if (Result != PacketReader::Result::Complete) { return false; }
        const auto Packet = Reader.TakePacket();
        if (!ExpectValid) { return !Packet; }
        return Packet && Packet->Id == 0x80 && Packet->Payload.size() == 254 &&
               std::ranges::all_of(Packet->Payload, [](auto Byte) { return Byte == 0x42; });
    };

    // 两字节包 ID 也计入阈值。长度恰好为 256 时必须压缩，255 时只加 Data Length = 0。
    std::vector<std::uint8_t> Payload(256, 0x42);
    Payload[0] = 0x80;
    Payload[1] = 0x01;
    const auto Small = PacketWriter::Frame(std::span(Payload).first(255), Framing);
    if (Small.size() != 258 || Small[0] != 0x80 || Small[1] != 2 || Small[2] != 0) { return false; }
    const auto Good = PacketWriter::Frame(Payload, Framing);
    if (Good.size() < 4 || Good.size() >= 128 || Good[1] != 0x80 || Good[2] != 2 || !ReadFrame(Good, true)) { return false; }

    auto Invalid = Good;
    ++Invalid[1];  // 声明解压长度 257，实际只有 256。
    if (!ReadFrame(Invalid, false)) { return false; }
    Invalid = Good;
    Invalid.back() ^= 1;  // 校验和错误
    if (!ReadFrame(Invalid, false)) { return false; }
    Invalid = Good;
    Invalid.pop_back();
    --Invalid[0];  // 外层帧完整，zlib 流被截断
    if (!ReadFrame(Invalid, false)) { return false; }
    Invalid = Good;
    Invalid.push_back(0);
    ++Invalid[0];  // zlib 流后存在多余字节
    return ReadFrame(Invalid, false);
}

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
    Scheduler.BeginBatch(1, StartedAt, 20ms);

    // 模拟批次尚未写完时客户端移动，新的视野已经重建待发队列。
    Scheduler.SetPendingChunks({{1, 0}, {2, 0}});
    if (Scheduler.Acknowledge(0.01f, StartedAt + 100ms)) { return false; }
    if (Scheduler.AcknowledgmentDeadline() != Clock::time_point::max() ||
        !Scheduler.DueBatch(StartedAt + 5s).empty()) {
        return false;
    }

    Scheduler.FinishBatch(StartedAt + 5s);
    if (Scheduler.AcknowledgmentDeadline() != StartedAt + 35s ||
        !Scheduler.DueBatch(StartedAt + 5s).empty()) {
        return false;
    }
    const auto Feedback = Scheduler.Acknowledge(2.0f, StartedAt + 5040ms);
    if (!Feedback || Feedback->ChunkCount != 1 || Feedback->Preparation != 20ms || Feedback->Write != 4980ms ||
        Feedback->AckWait != 40ms || Feedback->AppliedChunksPerTick != 2.0 || Scheduler.Acknowledge(0.01f, StartedAt + 5050ms)) {
        return false;
    }
    return Scheduler.AcknowledgmentDeadline() == Clock::time_point::max() &&
           Scheduler.DueBatch(StartedAt + 5s).size() == 2;
}

}  // namespace

int main() {
    int Sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, Sockets) != 0) { return 1; }
    const auto CompressionPass = TestCompression(Sockets[0], Sockets[1]);
    const auto PartialWritesPass = TestPartialWrites(Sockets[0], Sockets[1]);
    close(Sockets[0]);
    close(Sockets[1]);

    if (!CompressionPass) { std::cerr << "Packet compression failed threshold or zlib validation\n"; }
    if (!PartialWritesPass) { std::cerr << "Play outbox failed to resume partial writes in order\n"; }
    const auto ChunkDeadlinePass = TestChunkAcknowledgmentStartsAfterWrite();
    if (!ChunkDeadlinePass) { std::cerr << "Chunk acknowledgment deadline did not start after writing\n"; }
    return CompressionPass && PartialWritesPass && ChunkDeadlinePass ? 0 : 1;
}
