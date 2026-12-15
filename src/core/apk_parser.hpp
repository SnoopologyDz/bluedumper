#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <cstdint>
#include <optional>
#include <functional>

namespace bluedump::core {

struct RemoteZipEntry {
    std::string filename;
    uint16_t compression_method = 0; // 0 = stored, 8 = deflated
    uint32_t crc32 = 0;
    uint64_t compressed_size = 0;
    uint64_t uncompressed_size = 0;
    uint64_t local_header_offset = 0;
};

struct ApkDetails {
    std::string package_name;
    std::string label;
    std::string version_name;
    uint32_t version_code = 0;
    bool has_il2cpp = false;
    std::vector<std::string> abis;
    std::vector<uint8_t> icon_data;
    std::string icon_format; // "png", "webp", "jpg", "gif"
};

using ApkProgressCallback = std::function<void(const std::string& step, const std::string& detail, float percent)>;

struct ApkDumpResult {
    bool success = false;
    std::string package_name;
    std::string abi;
    std::string output_dir;
    std::string libil2cpp_path;
    std::string metadata_path;
    uint64_t libil2cpp_size = 0;
    uint64_t metadata_size = 0;
    int metadata_version = 0;
    int metadata_version_raw = 0;
    bool metadata_version_masked = false;
    bool lib_is_packed = false;
    bool metadata_is_encrypted = false;
    std::vector<std::string> apks_scanned;
    std::vector<std::string> warnings;
    std::string error_message;
};

class ApkParser {
public:
    ApkParser();
    ~ApkParser() = default;

    // Parse an APK remotely over ADB without downloading the whole file
    static std::optional<ApkDetails> parse_remote_apk(const std::string& remote_apk_path);

    // Parse an APK from a local file path
    static std::optional<ApkDetails> parse_local_apk(const std::string& local_apk_path);

    // Fast helper to fetch package metadata + icon during package refresh
    static std::optional<ApkDetails> fetch_package_details(
        const std::string& package_name,
        const std::string& known_apk_path = ""
    );

    // Fast helper to fetch only the app icon bytes + format ("png", "jpg", "webp", "gif")
    static bool fetch_package_icon(
        const std::string& package_name,
        std::vector<uint8_t>& out_icon_data,
        std::string& out_icon_format,
        const std::string& known_apk_path = ""
    );

    // Real APK extraction: scans base + split APKs via remote zip, extracts libil2cpp.so
    // and global-metadata.dat to <output_base_dir>/<package_name>/, checks ELF & metadata
    // magic, writes dump.json, and reports progress callbacks.
    static ApkDumpResult dump_apk_il2cpp(
        const std::string& package_name,
        const std::string& output_base_dir,
        const std::string& preferred_abi = "",
        ApkProgressCallback progress = nullptr
    );

    // Detect image format from magic bytes ("png", "jpg", "webp", "gif", or "")
    static std::string sniff_image_format(const std::vector<uint8_t>& bytes);

    // Helper to read and extract a specific file from a remote APK
    static std::vector<uint8_t> extract_remote_entry(const std::string& remote_apk_path,
                                                     const std::string& entry_filename,
                                                     uint64_t file_total_size = 0);

    // Helper to read and extract a specific file from a local APK
    static std::vector<uint8_t> extract_local_entry(const std::string& local_apk_path,
                                                    const std::string& entry_filename);

private:
    using RangeReader = std::function<std::vector<uint8_t>(uint64_t offset, uint64_t length)>;

    static bool parse_central_directory(
        const RangeReader& reader,
        uint64_t total_size,
        std::unordered_map<std::string, RemoteZipEntry>& out_entries
    );

    static std::vector<uint8_t> read_entry_data(
        const RangeReader& reader,
        const RemoteZipEntry& entry
    );

    static bool stream_entry_to_file(
        const RangeReader& reader,
        const RemoteZipEntry& entry,
        const std::string& dest_path,
        const std::function<void(uint64_t written, uint64_t total)>& on_chunk = nullptr
    );

    static std::optional<ApkDetails> parse_apk_with_reader(
        const RangeReader& reader,
        uint64_t total_size
    );

    static void parse_manifest(
        const std::vector<uint8_t>& manifest_bytes,
        ApkDetails& details,
        uint32_t& icon_res_id,
        uint32_t& label_res_id
    );

    static std::string resolve_string_resource(
        const std::vector<uint8_t>& arsc_bytes,
        uint32_t res_id
    );

    static std::vector<std::string> resolve_drawable_resource(
        const std::vector<uint8_t>& arsc_bytes,
        uint32_t res_id
    );

    static bool decompress_deflate(
        const uint8_t* compressed_data,
        size_t compressed_size,
        uint8_t* output_data,
        size_t output_size
    );
};

} // namespace bluedump::core
