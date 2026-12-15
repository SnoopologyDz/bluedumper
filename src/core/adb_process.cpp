#include "adb_process.hpp"
#include <sstream>
#include <iostream>
#include <chrono>

namespace bluedump::core {

std::wstring AdbProcess::to_wide(const std::string& utf8_str) {
    if (utf8_str.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8_str.data(), (int)utf8_str.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring result(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_str.data(), (int)utf8_str.size(), result.data(), len);
    return result;
}

std::string AdbProcess::to_utf8(const std::wstring& wide_str) {
    if (wide_str.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, wide_str.data(), (int)wide_str.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string result(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide_str.data(), (int)wide_str.size(), result.data(), len, nullptr, nullptr);
    return result;
}

AdbProcess::AdbProcess() {
    ZeroMemory(&m_proc_info, sizeof(m_proc_info));
}

AdbProcess::~AdbProcess() {
    kill();
    cleanup_handles();
}

void AdbProcess::cleanup_handles() {
    close_stdin();

    if (m_stdout_thread.joinable()) {
        m_stdout_thread.join();
    }
    if (m_stderr_thread.joinable()) {
        m_stderr_thread.join();
    }

    if (m_stdout_read) {
        CloseHandle(m_stdout_read);
        m_stdout_read = nullptr;
    }
    if (m_stderr_read) {
        CloseHandle(m_stderr_read);
        m_stderr_read = nullptr;
    }
    if (m_proc_info.hProcess) {
        CloseHandle(m_proc_info.hProcess);
        m_proc_info.hProcess = nullptr;
    }
    if (m_proc_info.hThread) {
        CloseHandle(m_proc_info.hThread);
        m_proc_info.hThread = nullptr;
    }
}

void AdbProcess::close_stdin() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stdin_write) {
        CloseHandle(m_stdin_write);
        m_stdin_write = nullptr;
    }
}

bool AdbProcess::write_stdin(const std::string& data) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_stdin_write || data.empty()) return false;
    DWORD written = 0;
    return WriteFile(m_stdin_write, data.data(), (DWORD)data.size(), &written, nullptr) != FALSE;
}

bool AdbProcess::is_running() const {
    if (!m_is_running) return false;
    if (!m_proc_info.hProcess) return false;
    DWORD exit_code = 0;
    if (GetExitCodeProcess(m_proc_info.hProcess, &exit_code)) {
        return exit_code == STILL_ACTIVE;
    }
    return false;
}

int AdbProcess::get_exit_code() const {
    return m_exit_code.load();
}

void AdbProcess::kill(uint32_t exit_code) {
    if (m_proc_info.hProcess && is_running()) {
        TerminateProcess(m_proc_info.hProcess, exit_code);
    }
}

bool AdbProcess::wait(uint32_t timeout_ms) {
    if (!m_proc_info.hProcess) return true;
    DWORD wait_res = WaitForSingleObject(m_proc_info.hProcess, timeout_ms);
    if (wait_res == WAIT_OBJECT_0) {
        DWORD code = 0;
        if (GetExitCodeProcess(m_proc_info.hProcess, &code)) {
            m_exit_code = (int)code;
        }
        m_is_running = false;
        if (m_callbacks.on_exit) {
            m_callbacks.on_exit(m_exit_code.load());
        }
        return true;
    }
    return false;
}

void AdbProcess::read_pipe_async(HANDLE pipe, bool is_stderr) {
    char buffer[4096];
    std::string line_accum;

    while (true) {
        DWORD bytes_read = 0;
        BOOL success = ReadFile(pipe, buffer, sizeof(buffer), &bytes_read, nullptr);
        if (!success || bytes_read == 0) {
            break;
        }

        if (!is_stderr && m_callbacks.on_stdout_raw) {
            m_callbacks.on_stdout_raw(buffer, bytes_read);
        }

        auto& line_cb = is_stderr ? m_callbacks.on_stderr_line : m_callbacks.on_stdout_line;
        if (line_cb) {
            for (DWORD i = 0; i < bytes_read; ++i) {
                char ch = buffer[i];
                if (ch == '\r') continue;
                if (ch == '\n') {
                    line_cb(line_accum);
                    line_accum.clear();
                } else {
                    line_accum.push_back(ch);
                }
            }
        }
    }

    auto& line_cb = is_stderr ? m_callbacks.on_stderr_line : m_callbacks.on_stdout_line;
    if (line_cb && !line_accum.empty()) {
        line_cb(line_accum);
    }
}

bool AdbProcess::start(const std::wstring& command_line,
                       const std::wstring& working_dir,
                       ProcessCallbacks callbacks,
                       const std::string& stdin_input) {
    cleanup_handles();
    m_callbacks = std::move(callbacks);
    m_exit_code = -1;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE stdin_read = nullptr;
    HANDLE stdout_write = nullptr;
    HANDLE stderr_write = nullptr;

    if (!CreatePipe(&stdin_read, &m_stdin_write, &sa, 0)) return false;
    SetHandleInformation(m_stdin_write, HANDLE_FLAG_INHERIT, 0);

    if (!CreatePipe(&m_stdout_read, &stdout_write, &sa, 0)) {
        CloseHandle(stdin_read);
        CloseHandle(m_stdin_write);
        m_stdin_write = nullptr;
        return false;
    }
    SetHandleInformation(m_stdout_read, HANDLE_FLAG_INHERIT, 0);

    if (!CreatePipe(&m_stderr_read, &stderr_write, &sa, 0)) {
        CloseHandle(stdin_read);
        CloseHandle(m_stdin_write);
        CloseHandle(m_stdout_read);
        CloseHandle(stdout_write);
        m_stdin_write = nullptr;
        m_stdout_read = nullptr;
        return false;
    }
    SetHandleInformation(m_stderr_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = stdin_read;
    si.hStdOutput = stdout_write;
    si.hStdError = stderr_write;

    std::wstring cmd_copy = command_line;
    const wchar_t* work_dir = working_dir.empty() ? nullptr : working_dir.c_str();

    BOOL success = CreateProcessW(
        nullptr,
        cmd_copy.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        work_dir,
        &si,
        &m_proc_info
    );

    // Close child handle copies in parent
    CloseHandle(stdin_read);
    CloseHandle(stdout_write);
    CloseHandle(stderr_write);

    if (!success) {
        cleanup_handles();
        return false;
    }

    m_is_running = true;

    if (!stdin_input.empty()) {
        write_stdin(stdin_input);
        close_stdin();
    } else {
        close_stdin();
    }

    m_stdout_thread = std::thread([this]() {
        read_pipe_async(m_stdout_read, false);
    });

    m_stderr_thread = std::thread([this]() {
        read_pipe_async(m_stderr_read, true);
    });

    return true;
}

ProcessResult AdbProcess::run_sync(const std::wstring& command_line,
                                  const std::wstring& working_dir,
                                  uint32_t timeout_ms,
                                  const std::string& stdin_input) {
    ProcessResult result;
    std::string out_str;
    std::string err_str;
    std::mutex out_mutex;

    ProcessCallbacks cb;
    cb.on_stdout_raw = [&](const char* data, size_t size) {
        std::lock_guard<std::mutex> lock(out_mutex);
        out_str.append(data, size);
    };
    cb.on_stderr_line = [&](const std::string& line) {
        std::lock_guard<std::mutex> lock(out_mutex);
        err_str.append(line);
        err_str.push_back('\n');
    };

    AdbProcess proc;
    if (!proc.start(command_line, working_dir, std::move(cb), stdin_input)) {
        result.exit_code = -1;
        result.stderr_str = "Failed to launch process: " + to_utf8(command_line);
        return result;
    }

    if (!proc.wait(timeout_ms)) {
        proc.kill();
        result.timed_out = true;
        result.exit_code = -1;
    } else {
        result.exit_code = proc.get_exit_code();
    }

    proc.cleanup_handles();

    result.stdout_str = std::move(out_str);
    result.stderr_str = std::move(err_str);
    return result;
}

ProcessResult AdbProcess::run_sync_bytes(const std::wstring& command_line,
                                        const std::wstring& working_dir,
                                        uint32_t timeout_ms,
                                        const std::string& stdin_input) {
    ProcessResult result;
    std::vector<uint8_t> out_bytes;
    std::string err_str;
    std::mutex out_mutex;

    ProcessCallbacks cb;
    cb.on_stdout_raw = [&](const char* data, size_t size) {
        std::lock_guard<std::mutex> lock(out_mutex);
        const uint8_t* udata = reinterpret_cast<const uint8_t*>(data);
        out_bytes.insert(out_bytes.end(), udata, udata + size);
    };
    cb.on_stderr_line = [&](const std::string& line) {
        std::lock_guard<std::mutex> lock(out_mutex);
        err_str.append(line);
        err_str.push_back('\n');
    };

    AdbProcess proc;
    if (!proc.start(command_line, working_dir, std::move(cb), stdin_input)) {
        result.exit_code = -1;
        result.stderr_str = "Failed to launch process: " + to_utf8(command_line);
        return result;
    }

    if (!proc.wait(timeout_ms)) {
        proc.kill();
        result.timed_out = true;
        result.exit_code = -1;
    } else {
        result.exit_code = proc.get_exit_code();
    }

    proc.cleanup_handles();

    result.stdout_bytes = std::move(out_bytes);
    result.stderr_str = std::move(err_str);
    return result;
}

} // namespace bluedump::core
