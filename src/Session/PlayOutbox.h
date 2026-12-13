#pragma once

#include "../Protocol/PacketFraming.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <vector>

// Play 阶段的待发包缓冲队列。它把“准备好一个包”和“把这个包完整写进 socket”分开，让客户端读得慢时，服务端也能继续处理入站包。
class PlayOutbox {
   public:
    using Clock = std::chrono::steady_clock;

    explicit PlayOutbox(PacketFraming a_Framing = {}) : m_Framing(a_Framing) {}

    [[nodiscard]] bool Enqueue(std::span<const std::uint8_t> a_Payload, std::function<void()> a_OnWritten = {});  // 将未压缩不含长度前缀的
    [[nodiscard]] bool              EnqueueFrame(std::vector<std::uint8_t> a_Bytes, std::function<void()> a_OnWritten);
    [[nodiscard]] bool              Flush(int a_Socket);  // 向客户端发包，一次发送一帧
    [[nodiscard]] bool              Empty() const { return m_Frames.empty(); }
    [[nodiscard]] Clock::time_point Deadline() const;

   private:
    struct Frame {
        std::vector<std::uint8_t> Bytes;
        Clock::time_point         Deadline;   // 这帧最晚写完的时间
        std::function<void()>     OnWritten;  // 整帧写完后的可选回调，例如区块批次结束帧写完后，等待客户端 ACK 倒计时
    };

    PacketFraming     m_Framing;
    std::deque<Frame> m_Frames;           // 待发送包等待队列的缓冲
    std::size_t       m_QueuedBytes = 0;  // 待发送总字节数
    std::size_t       m_FrontOffset = 0;
};
