#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <vector>
#include <functional>
#include <memory>
#include <thread>
#include <atomic>
#include <mutex>

namespace bluedump::core {

struct ProcessResult {
    int exit_code = -1;
    std::string stdout_str;
    std::string stderr_str;
    std::vector<uint8_t> stdout_bytes;
    bool timed_out = false;
    bool success() const { return exit_code == 0 && !timed_out; }
};

struct ProcessCallbacks {
    std::function<void(const std::string& line)> on_stdout_line;
    std::function<void(const std::string& line)> on_stderr_line;
    std::function<void(const char* data, size_t size)> on_stdout_raw;
    std::function<void(int exit_code)> on_exit;
};

class AdbProcess {
public:
    AdbProcess();
    ~AdbProcess();

    AdbProcess(const AdbProcess&) = delete;
    AdbProcess& operator=(const AdbProcess&) = delete;

    // Start an asynchronous process with redirected pipes and optional callbacks
    bool start(const std::wstring& command_line,
               const std::wstring& working_dir = L"",
               ProcessCallbacks callbacks = {},
               const std::string& stdin_input = "");

    // Write input data into the child process's standard input pipe
    bool write_stdin(const std::string& data);
    void close_stdin();

    // Check if child is still running
    bool is_running() const;

    // Wait for completion up to timeout_ms (INFINITE = wait indefinitely)
    bool wait(uint32_t timeout_ms = INFINITE);

    // Forcibly terminate the process
    void kill(uint32_t exit_code = 1);

    // Get current process exit code (returns -1 if still running)
    int get_exit_code() const;

    // Synchronous execution helper returning full captured text
    static ProcessResult run_sync(const std::wstring& command_line,
                                  const std::wstring& working_dir = L"",
                                  uint32_t timeout_ms = 60000,
                                  const std::string& stdin_input = "");

    // Synchronous execution helper returning binary stdout bytes (for exec-out / dd streams)
    static ProcessResult run_sync_bytes(const std::wstring& command_line,
                                        const std::wstring& working_dir = L"",
                                        uint32_t timeout_ms = 60000,
                                        const std::string& stdin_input = "");

    // Utility string conversion functions
    static std::wstring to_wide(const std::string& utf8_str);
    static std::string to_utf8(const std::wstring& wide_str);

private:
    void cleanup_handles();
    void read_pipe_async(HANDLE pipe, bool is_stderr);

    PROCESS_INFORMATION m_proc_info{};
    HANDLE m_stdin_write = nullptr;
    HANDLE m_stdout_read = nullptr;
    HANDLE m_stderr_read = nullptr;

    std::thread m_stdout_thread;
    std::thread m_stderr_thread;

    ProcessCallbacks m_callbacks;
    std::atomic<bool> m_is_running{false};
    std::atomic<int> m_exit_code{-1};
    mutable std::mutex m_mutex;
};

} // namespace bluedump::core
