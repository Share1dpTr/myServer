#include "PlayOutbox.h"

#include "../Protocol/PacketWriter.h"

#include <algorithm>
#include <cerrno>
#include <utility>

#include <sys/socket.h>

namespace {
constexpr std::size_t MaxQueuedBytes  = 2 * 1024 * 1024;
constexpr std::size_t MaxQueuedFrames = 8192;
constexpr std::size_t WriteBudget     = 64 * 1024;
constexpr std::size_t WriteCallBudget = 64;
constexpr auto        WriteTimeout    = std::chrono::seconds(15);
}  // namespace

// 将未压缩不含长度前缀的载荷压入队列
bool PlayOutbox::Enqueue(std::span<const std::uint8_t> a_Payload, std::function<void()> a_OnWritten) {
    return EnqueueFrame(PacketWriter::Frame(a_Payload, m_Framing), std::move(a_OnWritten));
}

// 帧(可能压缩)压入队列
bool PlayOutbox::EnqueueFrame(std::vector<std::uint8_t> a_Bytes, std::function<void()> a_OnWritten) {
    if (a_Bytes.empty() || a_Bytes.size() > MaxQueuedBytes - m_QueuedBytes || m_Frames.size() >= MaxQueuedFrames) { return false; }

    m_Frames.push_back({std::move(a_Bytes), Clock::now() + WriteTimeout, std::move(a_OnWritten)});
    m_QueuedBytes += m_Frames.back().Bytes.size();
    return true;
}

bool PlayOutbox::Flush(int a_Socket) {
    auto Remaining = WriteBudget;
    for (std::size_t Calls = 0; !Empty() && Remaining > 0 && Calls < WriteCallBudget; ++Calls) {
        if (Clock::now() >= Deadline()) { return false; }
        auto&      Front   = m_Frames.front();
        const auto Data    = std::span(Front.Bytes).subspan(m_FrontOffset);
        const auto Written = send(a_Socket, Data.data(), std::min(Data.size(), Remaining), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (Written < 0) {
            if (errno == EINTR) { continue; }
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }
        if (Written == 0) { return false; }

        const auto Count = static_cast<std::size_t>(Written);
        Remaining -= Count;
        m_FrontOffset += Count;

        // 队首这一帧是否已经完整写入 socket？
        if (m_FrontOffset == Front.Bytes.size()) {
            auto OnWritten = std::move(Front.OnWritten);
            m_QueuedBytes -= Front.Bytes.size();
            m_Frames.pop_front();
            m_FrontOffset = 0;
            if (OnWritten) { OnWritten(); }
        }
    }
    return true;
}

PlayOutbox::Clock::time_point PlayOutbox::Deadline() const {
    return Empty() ? Clock::time_point::max() : m_Frames.front().Deadline;
}
