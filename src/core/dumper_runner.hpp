#pragma once

#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <cstdint>

namespace bluedump::core {

struct Il2CppMethod {
    std::string name;
    std::string signature;
    std::string type_name;
    uint64_t rva = 0;
    uint64_t va = 0;
};

struct Il2CppType {
    std::string name;
    std::string namespace_name;
    std::string assembly_name;
    std::vector<Il2CppMethod> methods;
};

struct DumpArtifacts {
    bool success = false;
    std::string output_dir;
    std::string dump_cs_path;
    std::string il2cpp_h_path;
    std::string script_json_path;
    std::string dummy_dll_dir;
    uint64_t dump_cs_size = 0;
    uint64_t il2cpp_h_size = 0;
    uint64_t script_json_size = 0;
    size_t dummy_dll_count = 0;
    std::vector<std::string> log_lines;
    std::string error_message;

    // Fast indexed symbols for code_explorer
    std::vector<Il2CppType> parsed_types;
    std::vector<Il2CppMethod> parsed_methods;
};

using RunnerLogCallback = std::function<void(const std::string& line)>;
using RunnerProgressCallback = std::function<void(float percent, const std::string& status)>;

class DumperRunner {
public:
    DumperRunner() = default;
    ~DumperRunner() = default;

    // Find the patched Il2CppDumper.exe in tools/Il2CppDumper
    static std::string locate_dumper_exe(const std::string& hint = "");

    // Run Il2CppDumper with ForceDump, GenerateStruct, GenerateDummyDll
    static DumpArtifacts run_dumper(
        const std::string& dump_dir,
        const std::string& custom_exe_path = "",
        RunnerLogCallback log_cb = nullptr,
        RunnerProgressCallback progress_cb = nullptr
    );

    // Fast parser of script.json / dump.cs for symbols
    static bool parse_script_json(
        const std::string& script_json_path,
        std::vector<Il2CppType>& out_types,
        std::vector<Il2CppMethod>& out_methods,
        size_t max_methods = 100000
    );

    // Filter/search parsed methods by query string (case-insensitive substring)
    static std::vector<Il2CppMethod> search_methods(
        const std::vector<Il2CppMethod>& all_methods,
        const std::string& query,
        size_t max_results = 200
    );

private:
    static DumpArtifacts run_dumper_once(
        const std::string& dump_dir,
        const std::string& custom_exe_path,
        const std::string& output_subdir,
        RunnerLogCallback log_cb,
        RunnerProgressCallback progress_cb
    );

    static bool prepare_config(const std::string& exe_path, const std::string& target_dir, uint64_t image_base);

    // Alternate engine builds found next to the configured dumper (e.g. *.bak)
    static std::vector<std::string> list_dumper_candidates(const std::string& primary);
};

} // namespace bluedump::core
