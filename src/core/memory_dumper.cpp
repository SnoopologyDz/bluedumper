#include "memory_dumper.hpp"
#include "adb_manager.hpp"
#include "../../vendor/json/json.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>

#include <fstream>
#include <sstream>
#include <iostream>
#include <iomanip>
#include <filesystem>
#include <chrono>
#include <thread>
#include <algorithm>
#include <ctime>
#include <limits>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace bluedump::core {

namespace {

inline uint16_t read_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t read_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t read_u64(const uint8_t* p) {
    uint64_t val = 0;
    for (int i = 0; i < 8; ++i) {
        val |= (static_cast<uint64_t>(p[i]) << (i * 8));
    }
    return val;
}

inline void write_u32(uint8_t* p, uint32_t val) {
    p[0] = static_cast<uint8_t>(val & 0xFF);
    p[1] = static_cast<uint8_t>((val >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((val >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((val >> 24) & 0xFF);
}

inline void write_u64(uint8_t* p, uint64_t val) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((val >> (i * 8)) & 0xFF);
    }
}

std::string hex_u64(uint64_t value) {
    std::ostringstream ss;
    ss << "0x" << std::hex << value;
    return ss.str();
}

std::string current_timestamp_str() {
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &now);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_now);
    return std::string(buf);
}

struct TempSegmentGuard {
    std::string local_path;
    std::string remote_path;

    ~TempSegmentGuard() {
        if (!local_path.empty()) {
            std::error_code ec;
            fs::remove(local_path, ec);
        }
        if (!remote_path.empty()) {
            AdbManager::instance().shell_root("rm -f " + remote_path, 5000);
        }
    }
};

} // namespace

std::string MemoryDumper::calculate_sha256(const std::string& file_path) {
    HCRYPTPROV hProv = 0;
    HCRYPTHASH hHash = 0;
    if (!CryptAcquireContext(&hProv, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
        return "";
    }
    if (!CryptCreateHash(hProv, CALG_SHA_256, 0, 0, &hHash)) {
        CryptReleaseContext(hProv, 0);
        return "";
    }

    std::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        CryptDestroyHash(hHash);
        CryptReleaseContext(hProv, 0);
        return "";
    }

    std::vector<char> buffer(65536);
    while (file.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || file.gcount() > 0) {
        CryptHashData(hHash, reinterpret_cast<const BYTE*>(buffer.data()), static_cast<DWORD>(file.gcount()), 0);
    }

    BYTE hash_bytes[32];
    DWORD hash_len = sizeof(hash_bytes);
    std::string result;
    if (CryptGetHashParam(hHash, HP_HASHVAL, hash_bytes, &hash_len, 0)) {
        std::stringstream ss;
        for (DWORD i = 0; i < hash_len; ++i) {
            ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(hash_bytes[i]);
        }
        result = ss.str();
    }

    CryptDestroyHash(hHash);
    CryptReleaseContext(hProv, 0);
    return result;
}

std::vector<MemoryRegion> MemoryDumper::parse_maps(const std::string& maps_text) {
    std::vector<MemoryRegion> regions;
    std::stringstream ss(maps_text);
    std::string line;

    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        std::stringstream ls(line);
        std::string range, perms, offset_str, dev, inode;
        ls >> range >> perms >> offset_str >> dev >> inode;
        if (range.empty() || perms.empty()) continue;

        auto dash = range.find('-');
        if (dash == std::string::npos) continue;

        try {
            uint64_t start = std::stoull(range.substr(0, dash), nullptr, 16);
            uint64_t end = std::stoull(range.substr(dash + 1), nullptr, 16);
            uint64_t offset = std::stoull(offset_str, nullptr, 16);
            if (end <= start) continue;

            std::string remaining;
            std::getline(ls, remaining);
            auto pstart = remaining.find_first_not_of(" \t");
            std::string path = (pstart != std::string::npos) ? remaining.substr(pstart) : "";

            MemoryRegion reg;
            reg.start = start;
            reg.end = end;
            reg.offset = offset;
            reg.permissions = perms;
            reg.pathname = path;
            regions.push_back(std::move(reg));
        } catch (...) {
            continue;
        }
    }

    return regions;
}

std::vector<MemoryRegion> MemoryDumper::query_process_maps(int pid) {
    std::string maps_text = AdbManager::instance().shell_root("cat /proc/" + std::to_string(pid) + "/maps", 30000);
    return parse_maps(maps_text);
}

std::vector<MemoryRegion> MemoryDumper::wait_for_il2cpp(
    int pid,
    uint32_t timeout_seconds,
    ProgressCallback progress
) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        auto regions = query_process_maps(pid);
        for (const auto& reg : regions) {
            if (reg.pathname.find("libil2cpp.so") != std::string::npos) {
                return regions;
            }
        }

        if (progress) {
            progress("wait", "Waiting for libil2cpp.so to load in process " + std::to_string(pid) + "...", 10.0f);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
    }
    return {};
}

int MemoryDumper::normalize_elf_headers(const std::string& elf_file_path) {
    std::fstream file(elf_file_path, std::ios::in | std::ios::out | std::ios::binary);
    if (!file.is_open()) return 0;

    uint8_t head[64];
    file.read(reinterpret_cast<char*>(head), sizeof(head));
    if (file.gcount() < 64) return 0;

    if (head[0] != 0x7F || head[1] != 'E' || head[2] != 'L' || head[3] != 'F') {
        return 0;
    }

    int bits = (head[4] == 2) ? 64 : 32;
    file.seekg(0, std::ios::end);
    uint64_t file_size = static_cast<uint64_t>(file.tellg());

    int fixed_count = 0;

    if (bits == 64) {
        uint64_t phoff = read_u64(head + 32);
        uint64_t shoff = read_u64(head + 40);
        uint16_t phentsize = read_u16(head + 54);
        uint16_t phnum = read_u16(head + 56);
        uint16_t shentsize = read_u16(head + 58);
        uint16_t shnum = read_u16(head + 60);

        if (phentsize < 56) return 0;

        // First pass: find minimum PT_LOAD p_vaddr to support non-zero ELF load bias
        uint64_t min_vaddr = (std::numeric_limits<uint64_t>::max)();
        for (uint16_t i = 0; i < phnum; ++i) {
            uint64_t at = phoff + static_cast<uint64_t>(i) * phentsize;
            if (at + 56 > file_size) break;
            file.seekg(static_cast<std::streamoff>(at), std::ios::beg);
            uint8_t ph[56];
            file.read(reinterpret_cast<char*>(ph), 56);
            if (file.gcount() < 56) break;
            uint32_t p_type = read_u32(ph + 0);
            uint64_t p_vaddr = read_u64(ph + 16);
            if (p_type == 1) {
                min_vaddr = (std::min)(min_vaddr, p_vaddr);
            }
        }
        uint64_t load_bias = (min_vaddr != (std::numeric_limits<uint64_t>::max)())
            ? (min_vaddr & ~0xFFFULL)
            : 0ULL;

        // Normalize Program Headers (PT_LOAD)
        for (uint16_t i = 0; i < phnum; ++i) {
            uint64_t at = phoff + static_cast<uint64_t>(i) * phentsize;
            if (at + 56 > file_size) break;

            file.seekg(static_cast<std::streamoff>(at), std::ios::beg);
            uint8_t ph[56];
            file.read(reinterpret_cast<char*>(ph), 56);
            if (file.gcount() < 56) break;

            uint32_t p_type = read_u32(ph + 0);
            uint64_t p_offset = read_u64(ph + 8);
            uint64_t p_vaddr = read_u64(ph + 16);
            uint64_t p_filesz = read_u64(ph + 32);

            if (p_type == 1 && p_vaddr >= load_bias) {
                uint64_t target_offset = p_vaddr - load_bias;
                if (p_offset != target_offset && target_offset <= file_size && p_filesz <= file_size - target_offset) {
                    write_u64(ph + 8, target_offset);  // p_offset
                    write_u64(ph + 24, p_vaddr);       // p_paddr
                    file.seekp(static_cast<std::streamoff>(at), std::ios::beg);
                    file.write(reinterpret_cast<const char*>(ph), 56);
                    fixed_count++;
                }
            }
        }

        // Normalize Section Headers (SHF_ALLOC)
        if (shentsize >= 64) {
            for (uint16_t i = 0; i < shnum; ++i) {
                uint64_t at = shoff + static_cast<uint64_t>(i) * shentsize;
                if (at + 64 > file_size) break;

                file.seekg(static_cast<std::streamoff>(at), std::ios::beg);
                uint8_t sh[64];
                file.read(reinterpret_cast<char*>(sh), 64);
                if (file.gcount() < 64) break;

                uint64_t sh_flags = read_u64(sh + 8);
                uint64_t sh_addr = read_u64(sh + 16);
                uint64_t sh_offset = read_u64(sh + 24);
                uint64_t sh_size = read_u64(sh + 32);

                if ((sh_flags & 0x2) && sh_addr != 0 && sh_addr >= load_bias) {
                    uint64_t target_offset = sh_addr - load_bias;
                    if (sh_offset != target_offset && target_offset <= file_size && sh_size <= file_size - target_offset) {
                        write_u64(sh + 24, target_offset);
                        file.seekp(static_cast<std::streamoff>(at), std::ios::beg);
                        file.write(reinterpret_cast<const char*>(sh), 64);
                    }
                }
            }
        }
    } else { // 32-bit ELF
        uint32_t phoff = read_u32(head + 28);
        uint32_t shoff = read_u32(head + 32);
        uint16_t phentsize = read_u16(head + 42);
        uint16_t phnum = read_u16(head + 44);
        uint16_t shentsize = read_u16(head + 46);
        uint16_t shnum = read_u16(head + 48);

        if (phentsize < 32) return 0;

        uint32_t min_vaddr = (std::numeric_limits<uint32_t>::max)();
        for (uint16_t i = 0; i < phnum; ++i) {
            uint64_t at = static_cast<uint64_t>(phoff) + static_cast<uint64_t>(i) * phentsize;
            if (at + 32 > file_size) break;
            file.seekg(static_cast<std::streamoff>(at), std::ios::beg);
            uint8_t ph[32];
            file.read(reinterpret_cast<char*>(ph), 32);
            if (file.gcount() < 32) break;
            uint32_t p_type = read_u32(ph + 0);
            uint32_t p_vaddr = read_u32(ph + 8);
            if (p_type == 1) {
                min_vaddr = (std::min)(min_vaddr, p_vaddr);
            }
        }
        uint32_t load_bias = (min_vaddr != (std::numeric_limits<uint32_t>::max)())
            ? (min_vaddr & ~0xFFFU)
            : 0U;

        // Normalize Program Headers (PT_LOAD)
        for (uint16_t i = 0; i < phnum; ++i) {
            uint64_t at = static_cast<uint64_t>(phoff) + static_cast<uint64_t>(i) * phentsize;
            if (at + 32 > file_size) break;

            file.seekg(static_cast<std::streamoff>(at), std::ios::beg);
            uint8_t ph[32];
            file.read(reinterpret_cast<char*>(ph), 32);
            if (file.gcount() < 32) break;

            uint32_t p_type = read_u32(ph + 0);
            uint32_t p_offset = read_u32(ph + 4);
            uint32_t p_vaddr = read_u32(ph + 8);
            uint32_t p_filesz = read_u32(ph + 16);

            if (p_type == 1 && p_vaddr >= load_bias) {
                uint32_t target_offset = p_vaddr - load_bias;
                if (p_offset != target_offset &&
                    static_cast<uint64_t>(target_offset) <= file_size &&
                    static_cast<uint64_t>(p_filesz) <= file_size - target_offset) {
                    write_u32(ph + 4, target_offset);
                    write_u32(ph + 12, p_vaddr);
                    file.seekp(static_cast<std::streamoff>(at), std::ios::beg);
                    file.write(reinterpret_cast<const char*>(ph), 32);
                    fixed_count++;
                }
            }
        }

        // Normalize Section Headers (SHF_ALLOC)
        if (shentsize >= 40) {
            for (uint16_t i = 0; i < shnum; ++i) {
                uint64_t at = static_cast<uint64_t>(shoff) + static_cast<uint64_t>(i) * shentsize;
                if (at + 40 > file_size) break;

                file.seekg(static_cast<std::streamoff>(at), std::ios::beg);
                uint8_t sh[40];
                file.read(reinterpret_cast<char*>(sh), 40);
                if (file.gcount() < 40) break;

                uint32_t sh_flags = read_u32(sh + 8);
                uint32_t sh_addr = read_u32(sh + 12);
                uint32_t sh_offset = read_u32(sh + 16);
                uint32_t sh_size = read_u32(sh + 20);

                if ((sh_flags & 0x2) && sh_addr != 0 && sh_addr >= load_bias) {
                    uint32_t target_offset = sh_addr - load_bias;
                    if (sh_offset != target_offset &&
                        static_cast<uint64_t>(target_offset) <= file_size &&
                        static_cast<uint64_t>(sh_size) <= file_size - target_offset) {
                        write_u32(sh + 16, target_offset);
                        file.seekp(static_cast<std::streamoff>(at), std::ios::beg);
                        file.write(reinterpret_cast<const char*>(sh), 40);
                    }
                }
            }
        }
    }

    return fixed_count;
}

MetadataHeaderInfo MemoryDumper::read_metadata_header(const std::string& metadata_path) {
    MetadataHeaderInfo info{};
    std::ifstream file(metadata_path, std::ios::binary);
    if (!file.is_open()) return info;

    uint8_t buf[32];
    file.read(reinterpret_cast<char*>(buf), sizeof(buf));
    if (file.gcount() < 32) return info;

    info.magic = read_u32(buf + 0);
    info.version = static_cast<int32_t>(read_u32(buf + 4));
    info.version_raw = info.version;
    info.string_literal_offset = read_u32(buf + 8);
    info.string_literal_size = read_u32(buf + 12);
    info.is_valid = (info.magic == 0xFAB11BAF);
    return info;
}

bool MemoryDumper::normalize_metadata_version(
    const std::string& metadata_path,
    MetadataHeaderInfo& info,
    std::string& message
) {
    message.clear();
    if (!info.is_valid) return false;
    // Already a plain, sane IL2CPP metadata version: nothing to do.
    if (info.version >= 16 && info.version <= 400) return false;

    // Some titles mask the 4-byte version field so static dumpers bail out with
    // "not a valid metadata file" / "not a supported version". Recover the real
    // number from the usual transforms and keep it only if it lands in range.
    const int32_t raw = info.version;
    const int32_t candidates[3] = {
        static_cast<int32_t>(~static_cast<uint32_t>(raw)),  // bitwise NOT: -40 -> 39
        -raw,                                               // negation:     -40 -> 40
        static_cast<int32_t>(static_cast<uint32_t>(raw) & 0x7FFFFFFFu)  // drop sign bit
    };

    int32_t recovered = 0;
    for (int32_t candidate : candidates) {
        if (candidate >= 16 && candidate <= 400) { recovered = candidate; break; }
    }
    if (recovered == 0) return false;

    std::fstream patch(metadata_path, std::ios::in | std::ios::out | std::ios::binary);
    if (!patch.is_open()) return false;

    const uint8_t vlq[4] = {
        static_cast<uint8_t>(recovered & 0xFF),
        static_cast<uint8_t>((recovered >> 8) & 0xFF),
        static_cast<uint8_t>((recovered >> 16) & 0xFF),
        static_cast<uint8_t>((recovered >> 24) & 0xFF)
    };
    patch.seekp(4, std::ios::beg);
    patch.write(reinterpret_cast<const char*>(vlq), 4);
    patch.flush();
    if (!patch.good()) return false;

    info.version = recovered;
    info.version_masked = true;
    message = "global-metadata.dat version field was obfuscated (raw " + std::to_string(raw) +
              "); restored it to v" + std::to_string(recovered) + " so the dumper can parse it.";
    return true;
}

std::string MemoryDumper::extract_runtime_metadata(
    const std::string& package_name,
    const std::string& local_dest_path
) {
    std::vector<std::string> candidates = {
        "/data/data/" + package_name + "/files/il2cpp/Metadata/global-metadata.dat",
        "/data/data/" + package_name + "/files/il2cpp/global-metadata.dat",
        "/data/data/" + package_name + "/files/global-metadata.dat"
    };

    // Games are free to keep metadata elsewhere (custom data dirs, the native
    // lib dir, external storage). Root can see every app dir, so discover the
    // real location instead of guessing.
    {
        std::string find_cmd =
            "find /data/data/" + package_name +
            " /sdcard/Android/data/" + package_name +
            " /data/app -maxdepth 6 -name global-metadata.dat -type f 2>/dev/null";
        std::istringstream found_lines(AdbManager::instance().shell_root(find_cmd, 30000));
        std::string line;
        while (std::getline(found_lines, line)) {
            size_t begin = line.find_first_not_of(" \t\r");
            if (begin == std::string::npos) continue;
            size_t end = line.find_last_not_of(" \t\r");
            std::string path = line.substr(begin, end - begin + 1);
            if (path.empty() || path[0] != '/') continue;
            if (std::find(candidates.begin(), candidates.end(), path) == candidates.end()) {
                candidates.push_back(path);
            }
        }
    }

    const std::string tmp_remote = "/data/local/tmp/bluedump_meta.dat";

    for (const auto& path : candidates) {
        if (AdbManager::instance().get_remote_file_size(path) < 32) continue;

        std::string cp_cmd = "cp '" + path + "' " + tmp_remote + " && chmod 644 " + tmp_remote;
        AdbManager::instance().shell_root(cp_cmd, 30000);

        bool pulled = AdbManager::instance().pull_file(tmp_remote, local_dest_path, 120000);
        AdbManager::instance().shell_root("rm -f " + tmp_remote, 10000);

        std::error_code ec;
        if (pulled && fs::is_regular_file(local_dest_path, ec) && fs::file_size(local_dest_path, ec) > 0) {
            return path;
        }
    }

    return "";
}

DumpResult MemoryDumper::dump_root_memory(
    const std::string& package_name,
    const std::string& output_base_dir,
    ProgressCallback progress
) {
    DumpResult res;
    res.package_name = package_name;

    if (!AdbManager::instance().check_root()) {
        res.error_message = "Root access is required. Ensure root is enabled in BlueStacks settings.";
        return res;
    }

    if (progress) progress("init", "Checking target process status...", 5.0f);

    int pid = AdbManager::instance().get_package_pid(package_name);
    if (pid <= 0) {
        if (progress) progress("launch", "Launching app " + package_name + "...", 10.0f);
        AdbManager::instance().launch_package(package_name);

        for (int i = 0; i < 30; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            pid = AdbManager::instance().get_package_pid(package_name);
            if (pid > 0) break;
        }

        if (pid <= 0) {
            res.error_message = "Could not launch " + package_name + ". Launch it manually on BlueStacks first.";
            return res;
        }
    }

    res.pid = pid;
    if (progress) progress("attach", "Target PID: " + std::to_string(pid) + ". Waiting for libil2cpp.so...", 15.0f);

    auto regions = wait_for_il2cpp(pid, 120, progress);
    if (regions.empty()) {
        res.error_message = "libil2cpp.so not mapped in process. Make sure the game reaches the main title screen.";
        return res;
    }

    std::vector<MemoryRegion> lib_regions;
    for (const auto& reg : regions) {
        if (reg.pathname.find("libil2cpp.so") != std::string::npos && reg.size() > 0) {
            lib_regions.push_back(reg);
        }
    }

    if (lib_regions.empty()) {
        res.error_message = "Failed to isolate libil2cpp.so mappings.";
        return res;
    }

    std::sort(lib_regions.begin(), lib_regions.end(), [](const MemoryRegion& a, const MemoryRegion& b) {
        return a.start < b.start;
    });

    // Anchor around contiguous libil2cpp.so clusters (guard against huge virtual gaps)
    constexpr uint64_t MAX_CLUSTER_GAP = 64ULL * 1024 * 1024;   // 64 MB
    constexpr uint64_t MAX_IMAGE_SPAN  = 1024ULL * 1024 * 1024; // 1 GB safety cap

    struct Cluster {
        uint64_t start = 0;
        uint64_t end = 0;
        uint64_t mapped_bytes = 0;
        bool has_zero_offset_readable = false;
    };

    std::vector<Cluster> clusters;
    for (const auto& reg : lib_regions) {
        bool readable = (!reg.permissions.empty() && reg.permissions[0] == 'r');
        if (clusters.empty() || reg.start > clusters.back().end + MAX_CLUSTER_GAP) {
            Cluster c;
            c.start = reg.start;
            c.end = reg.end;
            c.mapped_bytes = reg.size();
            c.has_zero_offset_readable = (readable && reg.offset == 0);
            clusters.push_back(c);
        } else {
            clusters.back().end = (std::max)(clusters.back().end, reg.end);
            clusters.back().mapped_bytes += reg.size();
            if (readable && reg.offset == 0) {
                clusters.back().has_zero_offset_readable = true;
            }
        }
    }

    const Cluster* best_cluster = &clusters.front();
    for (const auto& c : clusters) {
        if (c.has_zero_offset_readable && !best_cluster->has_zero_offset_readable) {
            best_cluster = &c;
        } else if (c.has_zero_offset_readable == best_cluster->has_zero_offset_readable &&
                   c.mapped_bytes > best_cluster->mapped_bytes) {
            best_cluster = &c;
        }
    }

    if (clusters.size() > 1) {
        res.warnings.push_back("Detected " + std::to_string(clusters.size()) +
                               " disjoint libil2cpp.so address clusters; anchored at " +
                               hex_u64(best_cluster->start) + "-" + hex_u64(best_cluster->end) + ".");
    }

    uint64_t base = best_cluster->start;
    uint64_t end = best_cluster->end;
    if (end <= base) {
        res.error_message = "Invalid libil2cpp.so address range.";
        return res;
    }

    uint64_t total_size = end - base;
    if (total_size == 0 || total_size > MAX_IMAGE_SPAN) {
        res.error_message = "Computed libil2cpp.so virtual span (" + std::to_string(total_size) +
                            " bytes) is invalid or exceeds 1 GB safety limit.";
        return res;
    }
    res.image_base = base;

    // Collect readable mapped regions inside [base, end); skip guard pages (permissions[0] != 'r')
    std::vector<MemoryRegion> inside_regions;
    for (const auto& reg : regions) {
        if (reg.start >= base && reg.end <= end && reg.size() > 0) {
            if (reg.permissions.empty() || reg.permissions[0] != 'r') {
                continue;
            }
            inside_regions.push_back(reg);
        }
    }

    if (inside_regions.empty()) {
        res.error_message = "No readable memory mappings found in libil2cpp.so range.";
        return res;
    }

    std::sort(inside_regions.begin(), inside_regions.end(), [](const MemoryRegion& a, const MemoryRegion& b) {
        return a.start < b.start;
    });

    std::string out_dir = (fs::path(output_base_dir) / package_name / "memory").lexically_normal().string();
    std::error_code fs_ec;
    fs::create_directories(out_dir, fs_ec);
    res.output_dir = out_dir;

    std::string lib_path = (fs::path(out_dir) / "libil2cpp.so").string();
    res.libil2cpp_path = lib_path;

    // Create output file and pre-allocate to total_size (total_size is guaranteed > 0)
    {
        std::ofstream create_file(lib_path, std::ios::binary | std::ios::trunc);
        if (!create_file.is_open()) {
            res.error_message = "Cannot create output file: " + lib_path;
            return res;
        }
        create_file.seekp(static_cast<std::streamoff>(total_size - 1));
        char zero = 0;
        create_file.write(&zero, 1);
        if (!create_file.good()) {
            res.error_message = "Failed to pre-allocate output file to " + std::to_string(total_size) + " bytes.";
            return res;
        }
    }

    // Dump segments by virtual address
    std::fstream out_file(lib_path, std::ios::in | std::ios::out | std::ios::binary);
    if (!out_file.is_open()) {
        res.error_message = "Cannot open output file for segment writing: " + lib_path;
        return res;
    }

    size_t seg_count = inside_regions.size();
    uint64_t total_bytes_written = 0;

    for (size_t i = 0; i < seg_count; ++i) {
        const auto& reg = inside_regions[i];
        uint64_t size = reg.size();
        uint64_t start_blk = reg.start / 4096;
        uint64_t within = reg.start % 4096;
        uint64_t count_blk = (within + size + 4095) / 4096;

        std::string remote_seg = "/data/local/tmp/bluedump_seg" + std::to_string(i) + ".bin";
        std::string local_seg = (fs::path(out_dir) / ("_seg" + std::to_string(i) + ".bin")).string();
        TempSegmentGuard cleanup_guard{ local_seg, remote_seg };

        std::string dd_cmd = "rm -f " + remote_seg + "; dd if=/proc/" + std::to_string(pid) +
                             "/mem of=" + remote_seg + " bs=4096 skip=" + std::to_string(start_blk) +
                             " count=" + std::to_string(count_blk) + " 2>/dev/null; chmod 644 " + remote_seg + " 2>/dev/null";

        AdbManager::instance().shell_root(dd_cmd, 60000);

        if (!AdbManager::instance().pull_file(remote_seg, local_seg, 120000)) {
            res.error_message = "Failed to pull memory segment at " + hex_u64(reg.start) +
                                " (" + reg.permissions + "). The game may have exited.";
            return res;
        }

        std::ifstream seg_stream(local_seg, std::ios::binary);
        if (!seg_stream.is_open()) {
            res.error_message = "Failed to open pulled segment file: " + local_seg;
            return res;
        }

        if (within > 0) {
            seg_stream.seekg(static_cast<std::streamoff>(within), std::ios::beg);
        }

        std::vector<char> sbuf(static_cast<size_t>(size));
        seg_stream.read(sbuf.data(), static_cast<std::streamsize>(size));
        uint64_t bytes_read = static_cast<uint64_t>(seg_stream.gcount());
        seg_stream.close();

        if (bytes_read != size) {
            std::string msg = "Short read for segment at " + hex_u64(reg.start) + " (" + reg.permissions +
                              "): expected " + std::to_string(size) + " B, got " + std::to_string(bytes_read) + " B.";
            res.warnings.push_back(msg);
            if (bytes_read == 0 && reg.start == base) {
                res.error_message = msg + " Base ELF header segment could not be read.";
                return res;
            }
        }

        if (bytes_read > 0) {
            out_file.seekp(static_cast<std::streamoff>(reg.start - base), std::ios::beg);
            out_file.write(sbuf.data(), static_cast<std::streamsize>(bytes_read));
            if (!out_file.good()) {
                res.error_message = "Failed writing segment at offset " + hex_u64(reg.start - base);
                return res;
            }
            total_bytes_written += bytes_read;
        }

        if (progress) {
            float pct = 20.0f + (60.0f * static_cast<float>(i + 1) / static_cast<float>(seg_count));
            std::stringstream ss;
            ss << "Dumping libil2cpp.so (" << (i + 1) << "/" << seg_count << ") - "
               << ((reg.start - base + size) / (1024 * 1024)) << " MB";
            progress("dump_lib", ss.str(), pct);
        }
    }
    out_file.close();

    if (total_bytes_written == 0) {
        res.error_message = "No readable memory bytes were dumped from libil2cpp.so.";
        return res;
    }

    // Verify ELF header magic before normalizing
    {
        std::ifstream verify(lib_path, std::ios::binary);
        char magic[4]{};
        verify.read(magic, 4);
        if (verify.gcount() < 4 || magic[0] != 0x7F || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F') {
            res.error_message = "Dumped memory image does not start with an ELF header; keep the game running and try again.";
            return res;
        }
    }

    // Normalize ELF PT_LOAD and SHF_ALLOC headers
    if (progress) progress("normalize", "Normalizing ELF PT_LOAD headers...", 82.0f);
    res.elf_headers_normalized = normalize_elf_headers(lib_path);
    res.libil2cpp_size = fs::file_size(lib_path, fs_ec);

    // Extract decrypted global-metadata.dat
    if (progress) progress("metadata", "Extracting runtime global-metadata.dat...", 88.0f);
    std::string meta_path = (fs::path(out_dir) / "global-metadata.dat").string();
    std::string remote_src = extract_runtime_metadata(package_name, meta_path);
    if (!remote_src.empty()) {
        res.metadata_path = meta_path;
        res.metadata_size = fs::file_size(meta_path, fs_ec);
        auto meta_info = read_metadata_header(meta_path);
        std::string repair_msg;
        if (normalize_metadata_version(meta_path, meta_info, repair_msg)) {
            res.metadata_version_masked = true;
            res.warnings.push_back(repair_msg);
        }
        res.metadata_version = meta_info.version;
        res.metadata_version_raw = meta_info.version_raw;
        if (!meta_info.is_valid) {
            res.warnings.push_back("Runtime global-metadata.dat has an invalid magic header (may be encrypted).");
        }
    } else {
        // Fallback to previously extracted APK metadata if available
        fs::path apk_fallback = fs::path(output_base_dir) / package_name / "global-metadata.dat";
        if (fs::is_regular_file(apk_fallback, fs_ec) && fs::file_size(apk_fallback, fs_ec) > 0) {
            fs::copy_file(apk_fallback, meta_path, fs::copy_options::overwrite_existing, fs_ec);
            if (!fs_ec) {
                res.metadata_path = meta_path;
                res.metadata_size = fs::file_size(meta_path, fs_ec);
                auto meta_info = read_metadata_header(meta_path);
                std::string repair_msg;
                if (normalize_metadata_version(meta_path, meta_info, repair_msg)) {
                    res.metadata_version_masked = true;
                    res.warnings.push_back(repair_msg);
                }
                res.metadata_version = meta_info.version;
                res.metadata_version_raw = meta_info.version_raw;
                res.warnings.push_back("Using global-metadata.dat from APK extraction; if encrypted at runtime it may not match.");
            }
        }
        if (res.metadata_path.empty()) {
            res.warnings.push_back("Could not extract runtime global-metadata.dat from app data directory.");
        }
    }

    // Write dump.json
    json dump_meta;
    dump_meta["package"] = package_name;
    dump_meta["mode"] = "root";
    dump_meta["dumped_at"] = current_timestamp_str();
    dump_meta["pid"] = pid;
    dump_meta["image_base"] = base;
    dump_meta["libil2cpp"]["path"] = "libil2cpp.so";
    dump_meta["libil2cpp"]["size"] = res.libil2cpp_size;
    dump_meta["libil2cpp"]["sha256"] = calculate_sha256(lib_path);

    if (!res.metadata_path.empty()) {
        dump_meta["global_metadata"]["path"] = "global-metadata.dat";
        dump_meta["global_metadata"]["size"] = res.metadata_size;
        dump_meta["global_metadata"]["version"] = res.metadata_version;
        dump_meta["global_metadata"]["version_raw"] = res.metadata_version_raw;
        dump_meta["global_metadata"]["version_repaired"] = res.metadata_version_masked;
        dump_meta["global_metadata"]["sha256"] = calculate_sha256(meta_path);
    }

    dump_meta["output_dir"] = out_dir;
    dump_meta["warnings"] = res.warnings;

    std::ofstream dump_json_file((fs::path(out_dir) / "dump.json").string());
    if (dump_json_file.is_open()) {
        dump_json_file << dump_meta.dump(2);
    }

    if (progress) progress("complete", "Root memory dump complete! Saved to " + out_dir, 100.0f);
    res.success = true;
    return res;
}

} // namespace bluedump::core
