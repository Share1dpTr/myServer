#pragma once

#include "../Protocol/PacketFraming.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

struct ChunkData;

/**
 * @brief 为同一世界的多个连接提供统一的封帧配置，并缓存压缩后的区块数据帧。
 *
 * 服务器为每个世界创建一个实例。世界在加载区块或提交方块修改时分配新的快照版本号，
 * 因此多个玩家看到同一版本时可以复用帧，区块变化后也不会误用旧帧。
 *
 * @note 版本号只在同一世界内唯一。使用不同世界、协议版本或压缩阈值的连接不能共享此缓存。
 */
class SessionPackets {
   public:
    /// @param a_Framing 登录协商后使用的封帧配置，实例创建后不再改变。
    explicit SessionPackets(PacketFraming a_Framing) : Framing(a_Framing) {}

    const PacketFraming Framing;

    /**
     * @brief 从缓存取出区块帧，未命中时初始化
     * @param[in] a_Snapshot 世界提供的只读区块快照。版本号为 0 时跳过缓存
     * @return 包含长度前缀的完整帧，可直接交给 PlayOutbox::EnqueueFrame；封帧失败时返回空向量
     */
    [[nodiscard]] std::vector<std::uint8_t> FrameChunk(const ChunkData& a_Snapshot);

   private:
    // 缓存条目（Cache Entry）
    struct Entry {
        std::uint64_t             Revision = 0;  // 区块快照版本号
        std::vector<std::uint8_t> Bytes;         // 已压缩并封装好的完整数据帧
    };

    // 仅缓存不超过此大小的压缩帧；更大的帧仍正常发送。
    static constexpr std::size_t MaxEntryBytes = 4096;
    std::mutex                   m_Mutex;
    std::array<Entry, 1024>      m_Cache;  // 版本号取模选槽，完整版本号相等才算命中，冲突时覆盖旧条目
};
