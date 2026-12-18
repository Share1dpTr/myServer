#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

// 固定线程数、有界 FIFO。提交不等待空位，析构时执行完所有已接受任务。
class ThreadPool {
   public:
    ThreadPool(std::size_t a_Workers, std::size_t a_Capacity);
    ~ThreadPool();

    // 队列已满或停止接收时返回无效 future；任务异常由 future::get 传播。
    template <typename Function, typename... Args>
    [[nodiscard]] auto Submit(Function&& a_Function, Args&&... a_Args) {
        using Result = std::invoke_result_t<std::decay_t<Function>, std::decay_t<Args>...>;
        std::packaged_task<Result()> Task([Fn = std::forward<Function>(a_Function), ... Values = std::forward<Args>(a_Args)]() mutable -> Result {
            return std::invoke(std::move(Fn), std::move(Values)...);
        });
        auto                         Future = Task.get_future();
        {
            const std::lock_guard Lock(m_Mutex);
            if (m_Closing || m_Jobs.size() >= m_Capacity) { return std::future<Result>{}; }
            m_Jobs.emplace_back(std::move(Task));
        }
        m_Ready.notify_one();
        return Future;
    }

   private:
    void Run(std::stop_token a_Stop);

    const std::size_t                      m_Capacity;
    std::mutex                             m_Mutex;
    std::condition_variable_any            m_Ready;
    std::deque<std::packaged_task<void()>> m_Jobs;
    bool                                   m_Closing = false;
    std::vector<std::jthread>              m_Workers;  // 工作线程数
};
