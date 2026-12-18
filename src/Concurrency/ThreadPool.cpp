#include "ThreadPool.h"

#include <stdexcept>

ThreadPool::ThreadPool(std::size_t a_Workers, std::size_t a_Capacity) : m_Capacity(a_Capacity) {
    if (!a_Workers || !a_Capacity) { throw std::invalid_argument("ThreadPool requires workers and queue capacity"); }
    m_Workers.reserve(a_Workers);
    for (std::size_t I = 0; I < a_Workers; ++I) {
        m_Workers.emplace_back([this](std::stop_token Stop) { Run(Stop); });
    }
}

ThreadPool::~ThreadPool() {
    {
        const std::lock_guard Lock(m_Mutex);
        m_Closing = true;
    }
    m_Ready.notify_all();
}

void ThreadPool::Run(std::stop_token a_Stop) {
    while (true) {
        std::packaged_task<void()> Job;
        {
            std::unique_lock Lock(m_Mutex);
            m_Ready.wait(Lock, a_Stop, [this] { return m_Closing || !m_Jobs.empty(); });
            if (m_Jobs.empty()) { return; }
            Job = std::move(m_Jobs.front());
            m_Jobs.pop_front();
        }
        Job();
    }
}
