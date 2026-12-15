#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")

#include "adb_manager.hpp"

#include <filesystem>
#include <sstream>
#include <iostream>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace bluedump::core {

namespace {

std::string trim(const std::string& str) {
    auto start = str.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    auto end = str.find_last_not_of(" \t\r\n");
    return str.substr(start, end - start + 1);
}

std::string to_lower_copy(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item)) {
        if (!item.empty() && item.back() == '\r') {
            item.pop_back();
        }
        lines.push_back(item);
    }
    return lines;
}

std::string quote_sh(const std::string& cmd) {
    std::string result = "'";
    for (char c : cmd) {
        if (c == '\'') {
            result += "'\\''";
        } else {
            result.push_back(c);
        }
    }
    result += "'";
    return result;
}

// Wrap a remote shell command as a single Windows argv element. Without this,
// CreateProcess splits the command on spaces and adb re-quotes each token,
// corrupting paths (e.g. "/data/app/foo==/base.apk") and redirections.
std::wstring quote_win_arg(const std::string& text) {
    std::wstring w = AdbProcess::to_wide(text);
    std::wstring out;
    out.reserve(w.size() + 2);
    out.push_back(L'"');
    for (wchar_t c : w) {
        if (c == L'"') out.push_back(L'\\');
        out.push_back(c);
    }
    // A trailing backslash would otherwise escape the closing quote.
    if (!w.empty() && w.back() == L'\\') out.push_back(L'\\');
    out.push_back(L'"');
    return out;
}

std::string pretty_package_name(const std::string& pkg) {
    auto dot = pkg.find_last_of('.');
    std::string tail = (dot != std::string::npos) ? pkg.substr(dot + 1) : pkg;
    if (tail.empty()) return pkg;

    std::string formatted;
    for (size_t i = 0; i < tail.size(); ++i) {
        unsigned char cur = static_cast<unsigned char>(tail[i]);
        if (tail[i] == '_' || tail[i] == '-') {
            formatted.push_back(' ');
        } else if (i > 0 &&
                   std::islower(static_cast<unsigned char>(tail[i - 1])) &&
                   std::isupper(cur)) {
            formatted.push_back(' ');
            formatted.push_back(tail[i]);
        } else {
            formatted.push_back(tail[i]);
        }
    }
    if (!formatted.empty()) {
        formatted[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(formatted[0])));
    }
    return trim(formatted);
}

std::string resolve_adb_in_path_or_dir(const std::string& candidate) {
    if (candidate.empty()) return "";
    std::error_code ec;
    fs::path p(candidate);
    if (fs::is_directory(p, ec)) {
        for (const char* name : { "HD-Adb.exe", "adb.exe" }) {
            fs::path full = p / name;
            if (fs::is_regular_file(full, ec)) {
                return full.string();
            }
        }
    } else if (fs::is_regular_file(p, ec)) {
        return p.string();
    }
    return "";
}

struct WinsockGuard {
    bool initialized = false;
    WinsockGuard() {
        WSADATA wsa{};
        initialized = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WinsockGuard() {
        if (initialized) WSACleanup();
    }
};

} // namespace

AdbManager& AdbManager::instance() {
    static AdbManager s_instance;
    return s_instance;
}

AdbManager::AdbManager() {
    m_adb_path = locate_adb();
}

bool AdbManager::initialize(const std::string& custom_adb_path) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    std::string resolved = resolve_adb_in_path_or_dir(custom_adb_path);
    if (!resolved.empty()) {
        m_adb_path = resolved;
    } else {
        m_adb_path = locate_adb();
    }
    return !m_adb_path.empty();
}

std::string AdbManager::get_adb_path() const {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    return m_adb_path;
}

void AdbManager::set_adb_path(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    m_adb_path = path;
}

std::string AdbManager::locate_adb(const std::string& custom_path) {
    if (std::string resolved = resolve_adb_in_path_or_dir(custom_path); !resolved.empty()) {
        return resolved;
    }

    // 1. Environment variable ADB_PATH
    char* env_adb = nullptr;
    size_t env_len = 0;
    if (_dupenv_s(&env_adb, &env_len, "ADB_PATH") == 0 && env_adb) {
        std::string p(env_adb);
        free(env_adb);
        if (std::string resolved = resolve_adb_in_path_or_dir(p); !resolved.empty()) {
            return resolved;
        }
    }

    // 2. Known BlueStacks directories
    const std::vector<std::string> bluestacks_candidates = {
        "C:\\Program Files\\BlueStacks_nxt\\HD-Adb.exe",
        "C:\\Program Files (x86)\\BlueStacks_nxt\\HD-Adb.exe",
        "C:\\Program Files\\BlueStacks\\HD-Adb.exe",
        "C:\\Program Files (x86)\\BlueStacks\\HD-Adb.exe",
        "C:\\Program Files\\BlueStacks_nxt\\adb.exe",
        "C:\\Program Files (x86)\\BlueStacks_nxt\\adb.exe"
    };

    std::error_code ec;
    for (const auto& path : bluestacks_candidates) {
        if (fs::is_regular_file(path, ec)) {
            return path;
        }
    }

    // 3. Android SDK locations
    for (const char* var : { "ANDROID_HOME", "ANDROID_SDK_ROOT" }) {
        char* env_sdk = nullptr;
        if (_dupenv_s(&env_sdk, &env_len, var) == 0 && env_sdk) {
            std::string p = std::string(env_sdk) + "\\platform-tools\\adb.exe";
            free(env_sdk);
            if (fs::is_regular_file(p, ec)) return p;
        }
    }

    char* env_localappdata = nullptr;
    if (_dupenv_s(&env_localappdata, &env_len, "LOCALAPPDATA") == 0 && env_localappdata) {
        std::string p = std::string(env_localappdata) + "\\Android\\Sdk\\platform-tools\\adb.exe";
        free(env_localappdata);
        if (fs::is_regular_file(p, ec)) return p;
    }

    // 4. PATH search via "where"
    for (const wchar_t* query : { L"where adb.exe", L"where HD-Adb.exe" }) {
        ProcessResult where_res = AdbProcess::run_sync(query, L"", 5000);
        if (where_res.success()) {
            auto lines = split_lines(where_res.stdout_str);
            if (!lines.empty()) {
                std::string p = trim(lines[0]);
                if (fs::is_regular_file(p, ec)) {
                    return p;
                }
            }
        }
    }

    return "";
}

bool AdbManager::is_local_port_open(int port, int timeout_ms) {
    if (port <= 0 || port > 65535) return false;
    WinsockGuard wsa;
    if (!wsa.initialized) {
        // Fallback: allow adb connect to attempt directly if Winsock cannot init
        return true;
    }

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        return true;
    }

    u_long non_blocking = 1;
    ioctlsocket(sock, FIONBIO, &non_blocking);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    int rc = ::connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    bool open = false;
    if (rc == 0) {
        open = true;
    } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set write_set;
        fd_set err_set;
        FD_ZERO(&write_set);
        FD_ZERO(&err_set);
        FD_SET(sock, &write_set);
        FD_SET(sock, &err_set);

        timeval tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;

        int sel = ::select(0, nullptr, &write_set, &err_set, &tv);
        if (sel > 0 && FD_ISSET(sock, &write_set) && !FD_ISSET(sock, &err_set)) {
            int so_err = 0;
            int opt_len = sizeof(so_err);
            if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &opt_len) == 0 && so_err == 0) {
                open = true;
            }
        }
    }

    closesocket(sock);
    return open;
}

std::wstring AdbManager::build_command(const std::string& adb_subcmd) const {
    std::wstring cmd = L"\"" + AdbProcess::to_wide(m_adb_path) + L"\"";
    if (!m_selected_serial.empty()) {
        cmd += L" -s \"" + AdbProcess::to_wide(m_selected_serial) + L"\"";
    }
    cmd += L" " + AdbProcess::to_wide(adb_subcmd);
    return cmd;
}

std::vector<DeviceInfo> AdbManager::enumerate_devices() {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    std::vector<DeviceInfo> devices;
    if (m_adb_path.empty()) return devices;

    std::wstring cmd = L"\"" + AdbProcess::to_wide(m_adb_path) + L"\" devices -l";
    ProcessResult res = AdbProcess::run_sync(cmd, L"", 8000);
    if (!res.success()) return devices;

    auto lines = split_lines(res.stdout_str);
    for (size_t i = 1; i < lines.size(); ++i) {
        std::string line = trim(lines[i]);
        if (line.empty() || line[0] == '*') continue;

        std::stringstream ss(line);
        std::string serial, state;
        ss >> serial >> state;
        if (serial.empty()) continue;

        DeviceInfo info;
        info.serial = serial;
        info.state = state;

        std::string token;
        while (ss >> token) {
            if (token.rfind("model:", 0) == 0) {
                info.model = token.substr(6);
            }
        }

        devices.push_back(info);
    }

    // Fill detailed info for online devices
    std::string prev_serial = m_selected_serial;
    for (auto& dev : devices) {
        if (dev.state == "device") {
            m_selected_serial = dev.serial;
            dev.android_version = get_prop("ro.build.version.release");
            std::string sdk_str = get_prop("ro.build.version.sdk");
            try { dev.sdk_version = std::stoi(sdk_str); } catch (...) { dev.sdk_version = 0; }
            dev.primary_abi = get_prop("ro.product.cpu.abi");

            std::string abilist = get_prop("ro.product.cpu.abilist");
            if (abilist.empty()) abilist = dev.primary_abi;
            std::stringstream ss(abilist);
            std::string abi;
            while (std::getline(ss, abi, ',')) {
                std::string t = trim(abi);
                if (!t.empty()) dev.supported_abis.push_back(t);
            }

            if (dev.model.empty()) {
                dev.model = get_prop("ro.product.model");
                if (dev.model.empty()) dev.model = get_prop("ro.product.device");
                if (dev.model.empty()) dev.model = "BlueStacks";
            }

            dev.is_rooted = check_root();
        }
    }
    m_selected_serial = prev_serial;

    if (!devices.empty()) {
        if (m_selected_serial.empty()) {
            for (const auto& d : devices) {
                if (d.state == "device") {
                    m_selected_serial = d.serial;
                    m_cached_device = d;
                    break;
                }
            }
            if (m_selected_serial.empty()) {
                m_selected_serial = devices[0].serial;
                m_cached_device = devices[0];
            }
        } else {
            for (const auto& d : devices) {
                if (d.serial == m_selected_serial) {
                    m_cached_device = d;
                    break;
                }
            }
        }
    }

    return devices;
}

bool AdbManager::connect_bluestacks(int port) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_adb_path.empty()) m_adb_path = locate_adb();
    if (m_adb_path.empty()) return false;

    // Fast non-blocking TCP pre-check avoids 2-8s adb connect hangs on closed ports
    if (!is_local_port_open(port, 150)) {
        return false;
    }

    std::string address = "127.0.0.1:" + std::to_string(port);
    std::wstring cmd = L"\"" + AdbProcess::to_wide(m_adb_path) + L"\" connect " + AdbProcess::to_wide(address);
    ProcessResult res = AdbProcess::run_sync(cmd, L"", 4000);
    if (res.timed_out) return false;

    std::string out = to_lower_copy(res.stdout_str + " " + res.stderr_str);
    bool has_ok = (out.find("connected to") != std::string::npos ||
                   out.find("already connected") != std::string::npos);
    bool has_err = (out.find("unable") != std::string::npos ||
                    out.find("cannot") != std::string::npos ||
                    out.find("failed") != std::string::npos ||
                    out.find("refused") != std::string::npos ||
                    out.find("offline") != std::string::npos);
    if (has_ok && !has_err) {
        m_selected_serial = address;
        return true;
    }
    return false;
}

bool AdbManager::auto_connect_bluestacks() {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_adb_path.empty()) m_adb_path = locate_adb();
    if (m_adb_path.empty()) return false;

    // 1. Check if an online device is already attached
    auto devices = enumerate_devices();
    for (const auto& dev : devices) {
        if (dev.state == "device") {
            m_selected_serial = dev.serial;
            m_cached_device = dev;
            return true;
        }
    }

    // 2. Probe standard BlueStacks ports (non-blocking TCP check + fast adb connect)
    const std::vector<int> ports = { 5555, 5565, 5556, 5557, 5575, 5585 };
    for (int port : ports) {
        if (connect_bluestacks(port)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            auto updated_devices = enumerate_devices();
            std::string target = "127.0.0.1:" + std::to_string(port);
            for (const auto& dev : updated_devices) {
                if (dev.state == "device" && dev.serial == target) {
                    m_selected_serial = dev.serial;
                    m_cached_device = dev;
                    return true;
                }
            }
            for (const auto& dev : updated_devices) {
                if (dev.state == "device") {
                    m_selected_serial = dev.serial;
                    m_cached_device = dev;
                    return true;
                }
            }
        }
    }
    return false;
}

void AdbManager::select_device(const std::string& serial) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    m_selected_serial = serial;
    m_cached_device.reset();
}

std::optional<DeviceInfo> AdbManager::get_selected_device() {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_cached_device && !m_cached_device->model.empty()) return m_cached_device;
    if (m_selected_serial.empty()) {
        auto devs = enumerate_devices();
        for (const auto& d : devs) {
            if (d.state == "device") {
                m_selected_serial = d.serial;
                m_cached_device = d;
                return m_cached_device;
            }
        }
        return std::nullopt;
    }

    DeviceInfo info;
    info.serial = m_selected_serial;
    info.state = "device";
    info.model = get_prop("ro.product.model");
    if (info.model.empty()) info.model = "BlueStacks";
    info.android_version = get_prop("ro.build.version.release");
    std::string sdk_str = get_prop("ro.build.version.sdk");
    try { info.sdk_version = std::stoi(sdk_str); } catch (...) { info.sdk_version = 0; }
    info.primary_abi = get_prop("ro.product.cpu.abi");
    info.is_rooted = check_root();
    m_cached_device = info;
    return info;
}

std::string AdbManager::shell(const std::string& command, uint32_t timeout_ms) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_adb_path.empty()) return "";
    std::wstring cmd = build_command("shell " + AdbProcess::to_utf8(quote_win_arg(command)));
    ProcessResult res = AdbProcess::run_sync(cmd, L"", timeout_ms);
    return res.stdout_str;
}

std::string AdbManager::shell_root(const std::string& command, uint32_t timeout_ms) {
    std::string id_out = shell("id", 5000);
    if (id_out.find("uid=0") != std::string::npos) {
        return shell(command, timeout_ms);
    }
    return shell("su -c " + quote_sh(command), timeout_ms);
}

std::vector<uint8_t> AdbManager::exec_out(const std::string& command, uint32_t timeout_ms) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_adb_path.empty()) return {};
    std::wstring cmd = build_command("exec-out " + AdbProcess::to_utf8(quote_win_arg(command)));
    ProcessResult res = AdbProcess::run_sync_bytes(cmd, L"", timeout_ms);
    if (!res.success() && res.stdout_bytes.empty()) {
        return {};
    }
    return res.stdout_bytes;
}

bool AdbManager::pull_file(const std::string& remote_path, const std::string& local_path, uint32_t timeout_ms) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_adb_path.empty()) return false;
    std::error_code ec;
    fs::remove(local_path, ec);
    std::wstring cmd = build_command("pull \"" + remote_path + "\" \"" + local_path + "\"");
    ProcessResult res = AdbProcess::run_sync(cmd, L"", timeout_ms);
    return res.success() && fs::is_regular_file(local_path, ec);
}

std::vector<uint8_t> AdbManager::exec_out_root(const std::string& command, uint32_t timeout_ms) {
    std::string id_out = shell("id", 5000);
    if (id_out.find("uid=0") != std::string::npos) {
        return exec_out(command, timeout_ms);
    }
    return exec_out("su -c " + quote_sh(command), timeout_ms);
}

uint64_t AdbManager::get_remote_file_size(const std::string& remote_path) {
    // Only accept a bare integer on the first output line; error text such as
    // "stat: '/data/app/com.foo-1/base.apk': No such file" must not be parsed.
    auto parse_size = [](const std::string& text) -> uint64_t {
        std::string line = text.substr(0, text.find('\n'));
        size_t begin = line.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos) return 0;
        size_t end = line.find_last_not_of(" \t\r\n");
        std::string value = line.substr(begin, end - begin + 1);
        if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos) return 0;
        try { return std::stoull(value); } catch (...) { return 0; }
    };

    const std::string quoted = quote_sh(remote_path);
    uint64_t size = parse_size(shell("stat -c %s " + quoted, 5000));
    // /data/app and /data/data are not traversable by the shell user, so retry as root.
    if (size == 0) size = parse_size(shell_root("stat -c %s " + quoted, 5000));
    if (size == 0) size = parse_size(shell("wc -c < " + quoted, 5000));
    if (size == 0) size = parse_size(shell_root("wc -c < " + quoted, 5000));
    return size;
}

bool AdbManager::check_root() {
    std::string out = shell("id", 5000);
    if (out.find("uid=0") != std::string::npos) return true;
    out = shell("su -c id", 5000);
    return out.find("uid=0") != std::string::npos;
}

std::string AdbManager::get_prop(const std::string& prop_name) {
    std::string out = shell("getprop " + prop_name, 5000);
    return trim(out);
}

std::vector<std::string> AdbManager::get_package_apks(const std::string& package_name) {
    std::vector<std::string> paths;
    std::string out = shell("pm path " + quote_sh(package_name), 10000);
    for (const auto& line : split_lines(out)) {
        std::string trimmed = trim(line);
        if (trimmed.rfind("package:", 0) == 0) {
            std::string p = trim(trimmed.substr(8));
            if (!p.empty()) paths.push_back(p);
        }
    }
    if (paths.empty()) {
        // Fallback for older adbd: inspect dumpsys package codePath
        std::string dump = shell("dumpsys package " + quote_sh(package_name) + " | grep codePath", 10000);
        for (const auto& line : split_lines(dump)) {
            std::string s = trim(line);
            auto pos = s.find("codePath=");
            if (pos != std::string::npos) {
                std::string path = trim(s.substr(pos + 9));
                auto space = path.find_first_of(" \t");
                if (space != std::string::npos) path = path.substr(0, space);
                if (!path.empty()) {
                    if (to_lower_copy(path).ends_with(".apk")) {
                        paths.push_back(path);
                    } else {
                        paths.push_back(path + "/base.apk");
                    }
                    break;
                }
            }
        }
    }
    return paths;
}

int AdbManager::get_package_pid(const std::string& package_name) {
    std::string out = shell("pidof " + quote_sh(package_name), 5000);
    std::stringstream ss(out);
    int pid = 0;
    while (ss >> pid) {
        if (pid > 0) return pid;
    }
    return 0;
}

bool AdbManager::launch_package(const std::string& package_name) {
    std::string out = shell("monkey -p " + quote_sh(package_name) + " -c android.intent.category.LAUNCHER 1", 15000);
    return out.find("Events injected") != std::string::npos;
}

std::vector<PackageInfo> AdbManager::enumerate_packages(bool include_system) {
    std::vector<PackageInfo> packages;
    std::unordered_map<std::string, PackageInfo> pkg_map;

    // 1. Get all packages
    std::string all_pkgs = shell("pm list packages", 20000);
    for (const auto& line : split_lines(all_pkgs)) {
        std::string s = trim(line);
        if (s.rfind("package:", 0) == 0) {
            std::string name = trim(s.substr(8));
            if (!name.empty()) {
                PackageInfo info;
                info.package_name = name;
                info.label = pretty_package_name(name);
                pkg_map[name] = info;
            }
        }
    }

    // 2. Mark system packages
    std::string sys_pkgs = shell("pm list packages -s", 20000);
    for (const auto& line : split_lines(sys_pkgs)) {
        std::string s = trim(line);
        if (s.rfind("package:", 0) == 0) {
            std::string name = trim(s.substr(8));
            if (pkg_map.count(name)) {
                pkg_map[name].is_system = true;
            }
        }
    }

    // 3. Mark launchable activities
    std::string launcher_out = shell(
        "cmd package query-activities --brief -a android.intent.action.MAIN -c android.intent.category.LAUNCHER",
        30000
    );
    size_t launchable_count = 0;
    for (const auto& line : split_lines(launcher_out)) {
        std::string s = trim(line);
        auto slash = s.find('/');
        if (slash != std::string::npos) {
            std::string name = trim(s.substr(0, slash));
            if (pkg_map.count(name)) {
                pkg_map[name].is_launchable = true;
                ++launchable_count;
            }
        }
    }
    if (launchable_count == 0) {
        // Older Android images without `cmd package query-activities`
        for (auto& [name, info] : pkg_map) {
            if (!info.is_system) {
                info.is_launchable = true;
            }
        }
    }

    // 4. Query dumpsys package for primaryCpuAbi, codePath, versionName
    std::string dump = shell("dumpsys package", 60000);
    std::string current_pkg;
    for (const auto& line : split_lines(dump)) {
        std::string s = trim(line);
        if (s.rfind("Package [", 0) == 0) {
            auto end = s.find(']');
            if (end != std::string::npos) {
                current_pkg = trim(s.substr(9, end - 9));
            } else {
                current_pkg.clear();
            }
            continue;
        }

        if (current_pkg.empty() || !pkg_map.count(current_pkg)) continue;
        PackageInfo& info = pkg_map[current_pkg];

        if (s.rfind("primaryCpuAbi=", 0) == 0) {
            std::string abi = trim(s.substr(14));
            if (!abi.empty() && to_lower_copy(abi) != "null" && info.abi.empty()) {
                info.abi = abi;
            }
        } else if (s.rfind("codePath=", 0) == 0) {
            std::string path = trim(s.substr(9));
            if (!path.empty()) {
                if (to_lower_copy(path).ends_with(".apk")) {
                    info.apk_path = path;
                } else {
                    info.apk_path = path + "/base.apk";
                }
            }
        } else if (s.rfind("versionName=", 0) == 0) {
            info.version = trim(s.substr(12));
        }
    }

    for (auto& [name, info] : pkg_map) {
        if (!include_system && info.is_system && !info.is_launchable) {
            continue;
        }
        packages.push_back(std::move(info));
    }

    // Sort by launchable first, then alphabetical
    std::sort(packages.begin(), packages.end(), [](const PackageInfo& a, const PackageInfo& b) {
        if (a.is_launchable != b.is_launchable) {
            return a.is_launchable > b.is_launchable;
        }
        return a.label < b.label;
    });

    return packages;
}

} // namespace bluedump::core
