#include "task_queue.hpp"
#include <iostream>

namespace bluedump::core {

TaskQueue& TaskQueue::instance() {
    static TaskQueue s_instance;
    return s_instance;
}

TaskQueue::TaskQueue(size_t worker_threads) {
    m_workers.reserve(worker_threads);
    for (size_t i = 0; i < worker_threads; ++i) {
        m_workers.emplace_back([this]() {
            worker_loop();
        });
    }
}

TaskQueue::~TaskQueue() {
    shutdown();
}

void TaskQueue::shutdown() {
    {
        std::unique_lock<std::mutex> lock(m_queue_mutex);
        if (!m_running) return;
        m_running = false;
    }
    m_cv.notify_all();

    for (auto& worker : m_workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    m_workers.clear();
}

void TaskQueue::dispatch(std::function<void()> task) {
    if (!task) return;
    {
        std::unique_lock<std::mutex> lock(m_queue_mutex);
        if (!m_running) return;
        m_tasks.push(std::move(task));
    }
    m_cv.notify_one();
}

void TaskQueue::post_main(std::function<void()> callback) {
    if (!callback) return;
    std::unique_lock<std::mutex> lock(m_main_mutex);
    m_main_queue.push(std::move(callback));
}

void TaskQueue::drain_main_queue(size_t max_tasks) {
    std::vector<std::function<void()>> to_run;
    {
        std::unique_lock<std::mutex> lock(m_main_mutex);
        size_t count = 0;
        while (!m_main_queue.empty() && count < max_tasks) {
            to_run.push_back(std::move(m_main_queue.front()));
            m_main_queue.pop();
            count++;
        }
    }

    for (auto& task : to_run) {
        if (task) {
            try {
                task();
            } catch (const std::exception& e) {
                std::cerr << "[TaskQueue] Exception in main queue callback: " << e.what() << "\n";
            } catch (...) {
                std::cerr << "[TaskQueue] Unknown exception in main queue callback\n";
            }
        }
    }
}

void TaskQueue::worker_loop() {
    while (true) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(m_queue_mutex);
            m_cv.wait(lock, [this]() {
                return !m_running || !m_tasks.empty();
            });

            if (!m_running && m_tasks.empty()) {
                return;
            }

            task = std::move(m_tasks.front());
            m_tasks.pop();
            m_active_tasks++;
        }

        if (task) {
            try {
                task();
            } catch (const std::exception& e) {
                std::cerr << "[TaskQueue] Exception in background worker task: " << e.what() << "\n";
            } catch (...) {
                std::cerr << "[TaskQueue] Unknown exception in background worker task\n";
            }
        }

        m_active_tasks--;
    }
}

bool TaskQueue::is_busy() const {
    if (m_active_tasks > 0) return true;
    std::unique_lock<std::mutex> lock(m_queue_mutex);
    return !m_tasks.empty();
}

size_t TaskQueue::pending_tasks() const {
    std::unique_lock<std::mutex> lock(m_queue_mutex);
    return m_tasks.size();
}

} // namespace bluedump::core
