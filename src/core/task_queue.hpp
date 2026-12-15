#pragma once

#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>
#include <atomic>
#include <condition_variable>
#include <string>

namespace bluedump::core {

class TaskQueue {
public:
    static TaskQueue& instance();

    explicit TaskQueue(size_t worker_threads = std::max(2u, std::thread::hardware_concurrency()));
    ~TaskQueue();

    TaskQueue(const TaskQueue&) = delete;
    TaskQueue& operator=(const TaskQueue&) = delete;

    // Dispatches a task to the background worker pool
    void dispatch(std::function<void()> task);
    void enqueue(std::function<void()> task) { dispatch(std::move(task)); }

    // Dispatches a function returning a value to background pool, returning a future
    template<typename F, typename... Args>
    auto dispatch_future(F&& f, Args&&... args) -> std::future<std::invoke_result_t<F, Args...>> {
        using return_type = std::invoke_result_t<F, Args...>;
        auto task_pkg = std::make_shared<std::packaged_task<return_type()>>(
            std::bind(std::forward<F>(f), std::forward<Args>(args)...)
        );
        std::future<return_type> res = task_pkg->get_future();
        dispatch([task_pkg]() { (*task_pkg)(); });
        return res;
    }

    // Posts a callback to be executed on the UI/main thread during drain_main_queue()
    void post_main(std::function<void()> callback);

    // Call this from the main/rendering thread once per frame (e.g. inside ImGui loop)
    void drain_main_queue(size_t max_tasks = 64);

    // Stop and join all worker threads
    void shutdown();

    // Query status
    bool is_busy() const;
    size_t pending_tasks() const;
    size_t worker_count() const { return m_workers.size(); }

private:
    void worker_loop();

    std::vector<std::thread> m_workers;
    std::queue<std::function<void()>> m_tasks;
    mutable std::mutex m_queue_mutex;
    std::condition_variable m_cv;

    std::queue<std::function<void()>> m_main_queue;
    mutable std::mutex m_main_mutex;

    std::atomic<bool> m_running{true};
    std::atomic<size_t> m_active_tasks{0};
};

} // namespace bluedump::core
