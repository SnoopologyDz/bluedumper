#pragma once

#include "adb_process.hpp"
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <optional>

namespace bluedump::core {

struct DeviceInfo {
    std::string serial;
    std::string state; // "device", "offline", "unauthorized"
    std::string model;
    std::string android_version;
    int sdk_version = 0;
    std::string primary_abi;
    std::vector<std::string> supported_abis;
    bool is_rooted = false;

    std::string get_display_label() const {
        if (!model.empty() && !android_version.empty()) {
            return model + " (Android " + android_version + ")";
        }
        return !model.empty() ? model : serial;
    }
};

struct PackageInfo {
    std::string package_name;
    std::string label;
    std::string version;
    std::string abi;
    std::string apk_path;
    bool is_system = false;
    bool is_launchable = false;
    bool has_il2cpp = false;
    std::string icon_filename; // Cached png/webp icon file name or path
};

class AdbManager {
public:
    static AdbManager& instance();

    AdbManager();
    ~AdbManager() = default;

    // ADB path resolution
    bool initialize(const std::string& custom_adb_path = "");
    std::string get_adb_path() const;
    void set_adb_path(const std::string& path);
    static std::string locate_adb(const std::string& custom_path = "");

    // Device management
    std::vector<DeviceInfo> enumerate_devices();
    bool connect_bluestacks(int port = 5555);
    bool auto_connect_bluestacks();
    static bool is_local_port_open(int port, int timeout_ms = 150);
    void select_device(const std::string& serial);
    std::optional<DeviceInfo> get_selected_device();

    // Command execution
    std::string shell(const std::string& command, uint32_t timeout_ms = 30000);
    std::string shell_root(const std::string& command, uint32_t timeout_ms = 30000);
    std::vector<uint8_t> exec_out(const std::string& command, uint32_t timeout_ms = 60000);
    std::vector<uint8_t> exec_out_root(const std::string& command, uint32_t timeout_ms = 60000);
    bool pull_file(const std::string& remote_path, const std::string& local_path, uint32_t timeout_ms = 300000);
    uint64_t get_remote_file_size(const std::string& remote_path);

    // Root checks
    bool check_root();

    // Package queries
    std::vector<PackageInfo> enumerate_packages(bool include_system = false);
    std::vector<std::string> get_package_apks(const std::string& package_name);
    int get_package_pid(const std::string& package_name);
    bool launch_package(const std::string& package_name);

    // System properties
    std::string get_prop(const std::string& prop_name);

private:
    std::wstring build_command(const std::string& adb_subcmd) const;

    std::string m_adb_path;
    std::string m_selected_serial;
    std::optional<DeviceInfo> m_cached_device;
    mutable std::recursive_mutex m_mutex;
};

} // namespace bluedump::core
