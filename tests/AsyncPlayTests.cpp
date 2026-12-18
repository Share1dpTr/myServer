#include "Game/GameLoop.h"
#include "Protocol/PacketEncoding.h"
#include "Protocol/PacketReader.h"
#include "Protocol/PacketWriter.h"
#include "Session/PlaySession.h"
#include "Session/SessionPackets.h"
#include "World/FlatWorld.h"
#include "World/World.h"

#include <array>
#include <chrono>
#include <iostream>
#include <semaphore>
#include <stdexcept>
#include <thread>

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

void TestMoveDuringGeneration() {
    // 暂停出生区块的生成。连接必须仍能读取移动、发送新视区和新批次，且不发送过期区块。
    std::binary_semaphore Started{0}, Resume{0};
    auto Generate = [&](ChunkData& Chunk) {
        if (Chunk.m_Coordinates == ChunkCoordinates{0, 0}) {
            Started.release();
            Require(Resume.try_acquire_for(6s), "Spawn generation stalled");
        }
        FlatWorld::FillTerrain(Chunk);
    };
    auto Map = std::make_shared<World>(Generate, nullptr, SimulatorManager::Defaults(), SaveMode::Synchronous,
                                       ChunkLoadOptions{.Workers = 2, .ParallelGeneration = true});
    auto Players = std::make_shared<PlayerRegistry>();
    GameLoop Game(Map, Players);
    SessionPackets Packets({});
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

    PacketReader Reader;
    for (int Id : {0x30, 0x3e, 0x46, 0x5f, 0x26, 0x5c}) {
        const auto Packet = Reader.ReadBlocking(Client);
        Require(Packet && Packet->Id == Id, "Missing initialization packet");
    }
    Require(Started.try_acquire_for(2s), "No chunk request");
    Require(PacketWriter::Send(Client, std::array<std::uint8_t, 2>{0, 1}), "Teleport confirmation failed");
    std::vector<std::uint8_t> Move{0x1d};
    for (double Value : {512.5, 64.0, 0.5}) { PacketEncoding::AppendFloat64(Move, Value); }
    Move.push_back(1);
    Require(PacketWriter::Send(Client, Move), "Move failed");
    const auto View = Reader.ReadBlocking(Client);
    Require(View && View->Id == 0x5c && View->Payload.size() == 2 && View->Payload[0] == 32, "Movement blocked by spawn load");
    const auto Begin = Reader.ReadBlocking(Client);
    Require(Begin && Begin->Id == 0x0c, "New batch was not woken");
    const auto First = Reader.ReadBlocking(Client);
    Require(First && First->Id == 0x2c && First->Payload.size() >= 8 && First->Payload[3] == 32 && First->Payload[7] == 0,
            "Stale or out-of-order chunk");
    shutdown(Client, SHUT_RDWR);
    Session.join();
    if (Failure) { std::rethrow_exception(Failure); }
    Require(Map->GetStats().LoadingChunks == 1, "Disconnected client waited for the obsolete load");
    Resume.release();
}
}  // namespace

int main() {
    try {
        TestMoveDuringGeneration();
    } catch (const std::exception& Error) {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
