#include "Game/GameLoop.h"
#include "Protocol/ChunkDataSerializer.h"
#include "Protocol/PacketDecoding.h"
#include "Protocol/PacketEncoding.h"
#include "Protocol/PacketReader.h"
#include "Protocol/PacketWriter.h"
#include "Protocol/PlayPacketEncoder.h"
#include "Session/PlaySession.h"
#include "Session/SessionPackets.h"
#include "World/FlatWorld.h"
#include "World/World.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <iostream>
#include <semaphore>
#include <stdexcept>
#include <thread>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;

void Require(bool a_Ok, const char* a_Message) {
    if (!a_Ok) { throw std::runtime_error(a_Message); }
}

struct SocketPair {
    int Fd[2];
    SocketPair() { Require(socketpair(AF_UNIX, SOCK_STREAM, 0, Fd) == 0, "socketpair failed"); }
    ~SocketPair() {
        close(Fd[0]);
        close(Fd[1]);
    }
};

template <typename Test>
void WithSession(const std::shared_ptr<World>& Map, PacketFraming Framing, Test a_Test) {
    auto Players = std::make_shared<PlayerRegistry>();
    GameLoop Game(Map, Players);
    SessionPackets Packets(Framing);
    SocketPair Sockets;
    const int Client = Sockets.Fd[0], Server = Sockets.Fd[1];
    const timeval Timeout{2, 0};
    Require(setsockopt(Client, SOL_SOCKET, SO_RCVTIMEO, &Timeout, sizeof(Timeout)) == 0, "Socket timeout failed");
    std::exception_ptr Failure;
    std::jthread Session([&](std::stop_token Stop) {
        std::stop_callback Interrupt(Stop, [&] { shutdown(Server, SHUT_RDWR); });
        try {
            PlaySession Play(Server, *Map, *Players, Game, PlayerProfile{{}, "AsyncTest"}, Packets);
            Play.Run();
        } catch (...) { Failure = std::current_exception(); }
    });

    PacketReader Reader(Framing);
    for (int Id : {0x30, 0x3e, 0x46, 0x5f, 0x26, 0x5c}) {
        const auto Packet = Reader.ReadBlocking(Client);
        Require(Packet && Packet->Id == Id, "Missing initialization packet");
    }
    a_Test(Client, Reader);
    shutdown(Client, SHUT_RDWR);
    Session.join();
    if (Failure) { std::rethrow_exception(Failure); }
}

void MoveTo(int Client, PacketFraming Framing, double X) {
    Require(PacketWriter::Send(Client, std::array<std::uint8_t, 2>{0, 1}, Framing), "Teleport confirmation failed");
    std::vector<std::uint8_t> Move{0x1d};
    for (double Value : {X, 64.0, 0.5}) { PacketEncoding::AppendFloat64(Move, Value); }
    Move.push_back(1);
    Require(PacketWriter::Send(Client, Move, Framing), "Move failed");
}

struct PausedGenerator {
    ChunkCoordinates Paused;
    std::binary_semaphore Started{0}, Resume{0};

    void operator()(ChunkData& Chunk) {
        if (Chunk.m_Coordinates == Paused) {
            Started.release();
            Require(Resume.try_acquire_for(6s), "Generation stalled");
        }
        FlatWorld::FillTerrain(Chunk);
    }
};

void TestMoveDuringGeneration(ChunkCoordinates Paused) {
    // 分别在第一帧之前、已有部分帧和订阅时切换视区，旧批次不能泄漏到新视区。
    PausedGenerator Generate{Paused};
    auto Map = std::make_shared<World>(std::ref(Generate), nullptr, SimulatorManager::Defaults(), SaveMode::Synchronous,
                                      ChunkLoadOptions{.Workers = 2, .ParallelGeneration = true});
    std::shared_future<void> Obsolete;
    WithSession(Map, {}, [&](int Client, PacketReader& Reader) {
        Require(Generate.Started.try_acquire_for(2s), "No chunk request");
        Obsolete = Map->RequestChunk(Paused);
        if (Paused == ChunkCoordinates{0, 0}) {
            // 即使准备期限已过，首块未就绪也不能发空批次。
            pollfd Socket{Client, POLLIN, 0};
            Require(poll(&Socket, 1, 250) == 0, "Empty batch while waiting for first chunk");
        } else {
            Require(Map->SetBlock({0, 64, 0}, BlockType::Glass), "Could not edit prepared chunk");
        }
        MoveTo(Client, {}, 512.5);
        const auto View = Reader.ReadBlocking(Client);
        Require(View && View->Id == 0x5c && View->Payload.size() == 2 && View->Payload[0] == 32, "Movement blocked by spawn load");
        const auto Begin = Reader.ReadBlocking(Client);
        Require(Begin && Begin->Id == 0x0c, "New batch was not woken");
        const auto First = Reader.ReadBlocking(Client);
        Require(First && First->Id == 0x2c && First->Payload.size() >= 8 && First->Payload[3] == 32 && First->Payload[7] == 0,
                "Stale or out-of-order chunk");
        // 未压缩时会先达到字节预算，不应为第一批预取整个 17×17 视区。
        Require(Map->LoadedChunkCount() < 289, "Loaded the entire view before the byte-limited batch");
    });
    Require(Obsolete.wait_for(0s) == std::future_status::timeout, "Disconnected client waited for the obsolete load");
    Generate.Resume.release();
    Obsolete.get();
}

void TestPipelineWithSlowTail(bool WaitForDeadline) {
    constexpr PacketFraming Framing{256};
    // 向东移动一个区块，新的一列共 17 个。第 17 个进入预取窗口时，第一个应已封帧。
    PausedGenerator Generate{{9, 8}};
    auto Map = std::make_shared<World>(std::ref(Generate), nullptr, SimulatorManager::Defaults(), SaveMode::Synchronous,
                                      ChunkLoadOptions{.Workers = 2, .ParallelGeneration = true});
    WithSession(Map, Framing, [&](int Client, PacketReader& Reader) {
        const auto Expect = [&](const std::vector<std::uint8_t>& Expected, const char* Message) {
            const auto Packet = Reader.ReadBlocking(Client);
            Require(Packet && Packet->Id == Expected.front() && std::ranges::equal(Packet->Payload, std::span(Expected).subspan(1)), Message);
        };
        const auto Acknowledge = [&](float Rate) {
            std::vector<std::uint8_t> Ack{0x0a};
            PacketEncoding::AppendFloat32(Ack, Rate);
            Require(PacketWriter::Send(Client, Ack, Framing), "Batch acknowledgment failed");
        };
        // 冷启动时可能分多批，逐批验证实际数量，最后一批等移动后再确认。
        int Remaining = 289;
        while (Remaining > 0) {
            Expect(Protocol774::BuildChunkBatchStartPayload(), "Missing initial batch");
            std::uint32_t Count = 0;
            while (true) {
                const auto Packet = Reader.ReadBlocking(Client);
                Require(Packet.has_value(), "Incomplete initial view");
                if (Packet->Id == 0x0b) {
                    std::size_t Offset = 0;
                    std::uint32_t Reported = 0;
                    Require(Count && PacketDecoding::ReadVarInt(Packet->Payload, Offset, Reported) &&
                            Offset == Packet->Payload.size() && Reported == Count, "Wrong initial count");
                    break;
                }
                Require(Packet->Id == 0x2c && Remaining > 0, "Unexpected initial chunk");
                ++Count;
                --Remaining;
            }
            if (Remaining) { Acknowledge(289.0f); }
        }
        MoveTo(Client, Framing, 16.5);
        Expect(Protocol774::BuildViewPositionPayload(1, 0), "Wrong center");
        for (int I = 0; I < 17; ++I) {
            const auto Packet = Reader.ReadBlocking(Client);
            Require(Packet && Packet->Id == 0x25, "Missing unload");
        }
        Acknowledge(17.0f);
        Require(Generate.Started.try_acquire_for(2s), "Tail was not requested");

        constexpr BlockPosition First{9 * 16, 64, -8 * 16}, Visible{0, 64, 0};
        for (auto Type : {BlockType::Stone, BlockType::Glass}) {
            Require(Map->SetBlock(First, Type) && Map->SetBlock(Visible, Type), "Block change failed");
            Expect(Protocol774::BuildBlockUpdatePayload(Visible, Type), "Visible updates blocked or staged updates sent too early");
        }
        // 慢尾测试中不发任何额外事件，单靠 poll 的准备期限唤醒并提交前 16 块。
        if (!WaitForDeadline) { Generate.Resume.release(); }
        Expect(Protocol774::BuildChunkBatchStartPayload(), "Missing east batch");
        const int Count = WaitForDeadline ? 16 : 17;
        for (int Z = -8; Z < -8 + Count; ++Z) {
            ChunkData Original({9, Z});
            FlatWorld::FillTerrain(Original);
            Expect(Protocol774::SerializeChunk(Original), "Chunk order changed or early snapshot was not prepared");
        }
        Expect(Protocol774::BuildChunkBatchFinishedPayload(Count), "Wrong east batch count");
        Expect(Protocol774::BuildBlockUpdatePayload(First, BlockType::Glass), "Missing coalesced update after the batch");
        Require(Map->SetBlock(Visible, BlockType::Dirt), "Final change failed");
        Expect(Protocol774::BuildBlockUpdatePayload(Visible, BlockType::Dirt), "Duplicate deferred update");
        if (WaitForDeadline) {
            auto Tail = Map->RequestChunk(Generate.Paused);
            Require(Tail.wait_for(0s) == std::future_status::timeout, "Prefix did not precede the blocked tail");
            Generate.Resume.release();
            Tail.get();
            pollfd Socket{Client, POLLIN, 0};
            Require(poll(&Socket, 1, 100) == 0, "Tail sent before acknowledgment");
            Acknowledge(17.0f);
            Expect(Protocol774::BuildChunkBatchStartPayload(), "Missing tail batch");
            ChunkData Last(Generate.Paused);
            FlatWorld::FillTerrain(Last);
            Expect(Protocol774::SerializeChunk(Last), "Wrong chunk after early boundary");
            Expect(Protocol774::BuildChunkBatchFinishedPayload(1), "Wrong tail count");
        }
    });
}
}  // namespace

int main() {
    try {
        TestMoveDuringGeneration({0, 0});
        TestMoveDuringGeneration({-2, 0});  // 第 17 个区块
        TestPipelineWithSlowTail(false);
        TestPipelineWithSlowTail(true);
    } catch (const std::exception& Error) {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
