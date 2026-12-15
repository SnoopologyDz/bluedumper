#pragma once

#include <string>
#include <vector>
#include <functional>
#include <cstdint>
#include <optional>

namespace bluedump::core {

struct MemoryRegion {
    uint64_t start = 0;
    uint64_t end = 0;
    uint64_t offset = 0;
    std::string permissions;
    std::string pathname;

    uint64_t size() const { return end - start; }
};

struct MetadataHeaderInfo {
    uint32_t magic = 0;
    int32_t version = 0;
    int32_t version_raw = 0;      // version exactly as stored in the header (may be obfuscated)
    bool version_masked = false;  // header version was masked and has been restored
    uint32_t string_literal_offset = 0;
    uint32_t string_literal_size = 0;
    bool is_valid = false;
};

struct DumpResult {
    bool success = false;
    std::string package_name;
    int pid = 0;
    uint64_t image_base = 0;
    std::string output_dir;
    std::string libil2cpp_path;
    std::string metadata_path;
    uint64_t libil2cpp_size = 0;
    uint64_t metadata_size = 0;
    int metadata_version = 0;
    int metadata_version_raw = 0;
    bool metadata_version_masked = false;
    int elf_headers_normalized = 0;
    std::vector<std::string> warnings;
    std::string error_message;
};

using ProgressCallback = std::function<void(const std::string& step, const std::string& detail, float percent)>;

class MemoryDumper {
public:
    MemoryDumper() = default;
    ~MemoryDumper() = default;

    // Dump running game from root memory (/proc/<pid>/mem) without injection
    static DumpResult dump_root_memory(
        const std::string& package_name,
        const std::string& output_base_dir,
        ProgressCallback progress = nullptr
    );

    // Parse /proc/<pid>/maps output
    static std::vector<MemoryRegion> parse_maps(const std::string& maps_text);

    // Query /proc/<pid>/maps for a running process
    static std::vector<MemoryRegion> query_process_maps(int pid);

    // Waits until libil2cpp.so is mapped in the target process
    static std::vector<MemoryRegion> wait_for_il2cpp(
        int pid,
        uint32_t timeout_seconds = 120,
        ProgressCallback progress = nullptr
    );

    // Rewrites PT_LOAD and allocated section headers so file offsets match virtual addresses
    static int normalize_elf_headers(const std::string& elf_file_path);

    // Reads and validates global-metadata.dat header
    static MetadataHeaderInfo read_metadata_header(const std::string& metadata_path);

    // Detects an obfuscated metadata version field (negative / bit-inverted, e.g. -40 for v39)
    // and rewrites it in place when a sane version can be recovered, so the dumper engines
    // stop rejecting the file as "not a valid metadata file".
    static bool normalize_metadata_version(
        const std::string& metadata_path,
        MetadataHeaderInfo& info,
        std::string& message
    );

    // Extracts decrypted runtime global-metadata.dat from /data/data/<pkg>/files/
    static std::string extract_runtime_metadata(
        const std::string& package_name,
        const std::string& local_dest_path
    );

    // Computes lowercase hex SHA-256 of a local file
    static std::string calculate_sha256(const std::string& file_path);
};

} // namespace bluedump::core
