#include "SessionPackets.h"

#include "../Protocol/ChunkDataSerializer.h"
#include "../Protocol/PacketWriter.h"
#include "../World/ChunkData.h"

std::vector<std::uint8_t> SessionPackets::FrameChunk(const ChunkData& a_Snapshot) {
    // 查询缓存
    const auto Revision = a_Snapshot.m_Revision;
    auto&      Slot     = m_Cache[Revision % m_Cache.size()];
    if (Framing.CompressionEnabled() && Revision != 0) {
        const std::lock_guard Lock(m_Mutex);
        if (Slot.Revision == Revision) { return Slot.Bytes; }
    }

    // 序列化和压缩都在世界锁和缓存锁之外进行。并发未命中时允许重复计算。
    const auto Payload = Protocol774::SerializeChunk(a_Snapshot);
    auto       Bytes   = PacketWriter::Frame(Payload, Framing);
    if (Framing.ShouldCompress(Payload.size()) && Revision != 0 && !Bytes.empty() && Bytes.size() <= MaxEntryBytes) {
        const std::lock_guard Lock(m_Mutex);
        Slot = {Revision, Bytes};
    }
    return Bytes;
}
