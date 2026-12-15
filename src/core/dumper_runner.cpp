#include "dumper_runner.hpp"
#include "adb_process.hpp"
#include "../../vendor/json/json.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fstream>
#include <sstream>
#include <iostream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>
#include <atomic>
#include <unordered_map>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace bluedump::core {

namespace {

std::string get_executable_dir() {
    wchar_t path[MAX_PATH];
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return fs::path(path).parent_path().string();
    }
    return "";
}

std::string to_lower(std::string_view s) {
    std::string res;
    res.reserve(s.size());
    for (char c : s) {
        res.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return res;
}

void append_unique_path(std::vector<fs::path>& list, const fs::path& p) {
    std::error_code ec;
    fs::path norm = p.lexically_normal();
    for (const auto& existing : list) {
        if (existing == norm) return;
    }
    list.push_back(std::move(norm));
}

bool looks_like_pe(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) return false;
    char magic[2]{};
    f.read(magic, 2);
    return f.gcount() == 2 && magic[0] == 'M' && magic[1] == 'Z';
}

// Broken Il2CppDumper builds emit per-type stubs like
// "/*System.IndexOutOfRangeException: ...*/". Real dumps never contain that.
bool dump_cs_has_generator_errors(const std::string& dump_cs_path) {
    if (dump_cs_path.empty()) return false;
    std::ifstream f(dump_cs_path, std::ios::binary);
    if (!f.is_open()) return false;
    std::string buf(1 << 20, '\0');
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<size_t>(f.gcount()));
    return buf.find("/*System.") != std::string::npos;
}

int score_dump_attempt(const DumpArtifacts& a) {
    int score = 0;
    if (!a.dump_cs_path.empty() && a.dump_cs_size > 0) {
        score += 10 + static_cast<int>((std::min<uint64_t>)(a.dump_cs_size, 200ull << 20) / (128ull * 1024ull));
    }
    if (!a.script_json_path.empty() && a.script_json_size > 1024) score += 4000;
    if (a.dummy_dll_count > 0) score += 500;
    if (a.il2cpp_h_size > 0) score += 250;
    if (dump_cs_has_generator_errors(a.dump_cs_path)) score -= 20000;
    return score;
}

// Among failed attempts, the most actionable message wins: a layout mismatch from an
// engine that got past the version gate says far more than "unsupported version".
int error_rank(const std::string& message) {
    std::string low = to_lower(message);
    if (low.find("unsupported layout") != std::string::npos ||
        low.find("expected item size") != std::string::npos) return 3;
    if (low.find("protected") != std::string::npos ||
        low.find("not a valid metadata") != std::string::npos) return 2;
    if (low.find("does not support metadata") != std::string::npos) return 1;
    return 0;
}

bool attempt_is_usable(const DumpArtifacts& a) {
    return a.success &&
           !a.script_json_path.empty() &&
           !dump_cs_has_generator_errors(a.dump_cs_path);
}

} // namespace

std::string DumperRunner::locate_dumper_exe(const std::string& hint) {
    std::error_code ec;
    if (!hint.empty()) {
        fs::path hp(hint);
        if (fs::is_regular_file(hp, ec)) {
            return fs::canonical(hp, ec).string();
        }
        if (fs::is_directory(hp, ec)) {
            for (const char* name : { "Il2CppDumper.exe", "Il2CppDumper-x86.exe" }) {
                fs::path sub = hp / name;
                if (fs::is_regular_file(sub, ec)) {
                    return fs::canonical(sub, ec).string();
                }
            }
        }
    }

    std::vector<fs::path> search_roots;
    append_unique_path(search_roots, fs::current_path(ec));

    std::string exe_dir = get_executable_dir();
    if (!exe_dir.empty()) {
        fs::path cur(exe_dir);
        for (int depth = 0; depth < 5; ++depth) {
            append_unique_path(search_roots, cur);
            if (!cur.has_parent_path() || cur == cur.parent_path()) break;
            cur = cur.parent_path();
        }
    }

    for (const auto& root : search_roots) {
        for (const char* rel : { "tools/Il2CppDumper/Il2CppDumper.exe", "tools/Il2CppDumper/Il2CppDumper-x86.exe" }) {
            fs::path cand = root / rel;
            if (fs::is_regular_file(cand, ec)) {
                fs::path canon = fs::canonical(cand, ec);
                return ec ? cand.string() : canon.string();
            }
        }
    }

    return "";
}

bool DumperRunner::prepare_config(const std::string& exe_path, const std::string& target_dir, uint64_t image_base) {
    // Read config.json next to Il2CppDumper.exe as a read-only template ONLY; never mutate it.
    fs::path exe_p(exe_path);
    fs::path template_config_path = exe_p.parent_path() / "config.json";

    json config = json::object();
    std::error_code ec;
    if (fs::is_regular_file(template_config_path, ec)) {
        try {
            std::ifstream file(template_config_path);
            if (file.is_open()) {
                json parsed = json::parse(file);
                if (parsed.is_object()) {
                    config = std::move(parsed);
                }
            }
        } catch (...) {
            config = json::object();
        }
    }

    config["RequireAnyKey"] = false;
    config["ForceDump"] = (image_base > 0);
    config["NoRedirectedPointer"] = (image_base == 0);
    config["GenerateStruct"] = true;
    config["GenerateDummyDll"] = true;

    // Write config.json ONLY into target_dir (CppDump/ working directory)
    try {
        fs::create_directories(target_dir, ec);
        fs::path target_cfg_path = fs::path(target_dir) / "config.json";
        std::ofstream target_file(target_cfg_path, std::ios::trunc);
        if (!target_file.is_open()) {
            return false;
        }
        target_file << config.dump(2);
        return target_file.good();
    } catch (...) {
        return false;
    }
}

DumpArtifacts DumperRunner::run_dumper_once(
    const std::string& dump_dir,
    const std::string& custom_exe_path,
    const std::string& output_subdir,
    RunnerLogCallback log_cb,
    RunnerProgressCallback progress_cb
) {
    DumpArtifacts artifacts;

    std::string exe_path = locate_dumper_exe(custom_exe_path);
    if (exe_path.empty()) {
        artifacts.error_message = "Il2CppDumper.exe not found in tools/Il2CppDumper.";
        return artifacts;
    }

    // Build ordered candidate directories relative to CWD and exe_dir (no hardcoded user paths).
    // Always prefer <dir>/memory over <dir>/ when both exist, matching core/il2cppdumper._inputs().
    std::error_code ec;
    fs::path input_path(dump_dir);
    std::vector<fs::path> base_candidates;

    if (input_path.is_absolute()) {
        append_unique_path(base_candidates, input_path);
    } else {
        std::vector<fs::path> search_roots;
        append_unique_path(search_roots, fs::current_path(ec));

        std::string exe_dir = get_executable_dir();
        if (!exe_dir.empty()) {
            fs::path cur(exe_dir);
            for (int depth = 0; depth < 5; ++depth) {
                append_unique_path(search_roots, cur);
                if (!cur.has_parent_path() || cur == cur.parent_path()) break;
                cur = cur.parent_path();
            }
        }

        for (const auto& root : search_roots) {
            append_unique_path(base_candidates, root / input_path);
            append_unique_path(base_candidates, root / "dumps" / input_path);
        }
    }

    std::vector<fs::path> ordered_dirs;
    for (const auto& base : base_candidates) {
        std::string filename_lower = to_lower(base.filename().string());
        if (filename_lower == "memory") {
            append_unique_path(ordered_dirs, base);
        } else {
            append_unique_path(ordered_dirs, base / "memory");
            append_unique_path(ordered_dirs, base);
        }
    }

    std::string working_dir, so_path, metadata_path, dump_json_path;
    bool found_inputs = false;
    fs::file_time_type newest_input{};

    // A package can hold both an APK extraction (dumps/<pkg>/) and a root memory dump
    // (dumps/<pkg>/memory/). Use the most recently produced set, otherwise an APK run
    // silently re-dumps the stale memory image (and inherits its runtime image base).
    for (const auto& cand : ordered_dirs) {
        fs::path cand_so = cand / "libil2cpp.so";
        fs::path cand_meta = cand / "global-metadata.dat";
        if (!fs::is_regular_file(cand_so, ec) || !fs::is_regular_file(cand_meta, ec)) continue;

        std::error_code time_ec;
        fs::file_time_type stamp = fs::last_write_time(cand_so, time_ec);
        bool newer = !found_inputs || time_ec || stamp > newest_input;
        if (!newer) continue;

        working_dir = cand.string();
        so_path = cand_so.string();
        metadata_path = cand_meta.string();
        dump_json_path = (cand / "dump.json").string();
        found_inputs = true;
        if (!time_ec) newest_input = stamp;
    }

    if (!found_inputs) {
        artifacts.error_message = "Missing libil2cpp.so or global-metadata.dat for \"" + dump_dir + "\". Dump the game first.";
        return artifacts;
    }

    try {
        so_path = fs::absolute(so_path, ec).lexically_normal().string();
        metadata_path = fs::absolute(metadata_path, ec).lexically_normal().string();
        working_dir = fs::absolute(working_dir, ec).lexically_normal().string();
        exe_path = fs::absolute(exe_path, ec).lexically_normal().string();
    } catch (...) {}

    uint64_t image_base = 0;
    if (fs::is_regular_file(dump_json_path, ec)) {
        try {
            std::ifstream jf(dump_json_path);
            json meta = json::parse(jf);
            if (meta.contains("image_base")) {
                if (meta["image_base"].is_number_unsigned() || meta["image_base"].is_number_integer()) {
                    image_base = meta["image_base"].get<uint64_t>();
                } else if (meta["image_base"].is_string()) {
                    std::string s = meta["image_base"].get<std::string>();
                    if (!s.empty()) {
                        image_base = std::stoull(s, nullptr, 16);
                    }
                }
            }
        } catch (...) {}
    }

    std::string out_dir = (fs::path(working_dir) / output_subdir).lexically_normal().string();
    fs::create_directories(out_dir, ec);
    artifacts.output_dir = out_dir;

    if (!prepare_config(exe_path, out_dir, image_base)) {
        artifacts.error_message = "Failed to write Il2CppDumper config.json in working directory: " + out_dir;
        return artifacts;
    }

    std::stringstream stdin_stream;
    if (image_base > 0) {
        stdin_stream << std::hex << image_base << "\n";
    }

    if (progress_cb) progress_cb(5.0f, "Starting Il2CppDumper engine...");
    if (log_cb) {
        std::stringstream ss;
        if (image_base > 0) {
            ss << "[BlueDump] Target base: 0x" << std::hex << image_base;
        } else {
            ss << "[BlueDump] Mode: static/APK (no image_base)";
        }
        log_cb(ss.str());
    }

    std::wstring cmd = L"\"" + AdbProcess::to_wide(exe_path) + L"\" \"" +
                       AdbProcess::to_wide(so_path) + L"\" \"" +
                       AdbProcess::to_wide(metadata_path) + L"\" \"" +
                       AdbProcess::to_wide(out_dir) + L"\"";

    std::atomic<uint64_t> output_lines{0};

    ProcessCallbacks callbacks;
    callbacks.on_stdout_line = [&](const std::string& line) {
        artifacts.log_lines.push_back(line);
        output_lines.fetch_add(1, std::memory_order_relaxed);
        if (log_cb) log_cb(line);

        if (progress_cb) {
            if (line.find("Initializing metadata") != std::string::npos) progress_cb(20.0f, "Parsing metadata tables...");
            else if (line.find("Dumping...") != std::string::npos) progress_cb(40.0f, "Dumping C# symbols...");
            else if (line.find("Generate struct...") != std::string::npos) progress_cb(65.0f, "Generating il2cpp.h structs...");
            else if (line.find("Generate dummy dll...") != std::string::npos) progress_cb(85.0f, "Generating DummyDll assemblies...");
            else if (line.find("Done!") != std::string::npos) progress_cb(95.0f, "Il2CppDumper completed.");
        }
    };

    callbacks.on_stderr_line = [&](const std::string& line) {
        artifacts.log_lines.push_back(line);
        output_lines.fetch_add(1, std::memory_order_relaxed);
        if (log_cb) log_cb("[ERROR] " + line);
    };

    AdbProcess process;
    if (!process.start(cmd, AdbProcess::to_wide(out_dir), callbacks, stdin_stream.str())) {
        artifacts.error_message = "Failed to launch Il2CppDumper.exe";
        return artifacts;
    }

    // Real dumps finish in well under two minutes. Rather than blocking on a long
    // fixed timeout, watch for progress and give up quickly once the engine goes quiet.
    {
        using clock = std::chrono::steady_clock;
        constexpr auto kIdleLimit = std::chrono::seconds(90);
        constexpr auto kHardLimit = std::chrono::minutes(10);

        auto started = clock::now();
        auto last_output = started;
        uint64_t seen_lines = 0;

        while (process.is_running()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));

            uint64_t current_lines = output_lines.load(std::memory_order_relaxed);
            if (current_lines != seen_lines) {
                seen_lines = current_lines;
                last_output = clock::now();
            }

            if (clock::now() - last_output > kIdleLimit) {
                process.kill();
                artifacts.error_message = "Il2CppDumper stalled: no output for 90 seconds.";
                if (progress_cb) progress_cb(0.0f, "Il2CppDumper stalled");
                return artifacts;
            }
            if (clock::now() - started > kHardLimit) {
                process.kill();
                artifacts.error_message = "Il2CppDumper timed out after 10 minutes.";
                return artifacts;
            }
        }
    }

    fs::path dump_cs_p = fs::path(out_dir) / "dump.cs";
    fs::path il2cpp_h_p = fs::path(out_dir) / "il2cpp.h";
    fs::path structs_txt_p = fs::path(out_dir) / "structs.txt";
    fs::path script_json_p = fs::path(out_dir) / "script.json";
    fs::path dummy_dll_p = fs::path(out_dir) / "DummyDll";

    bool dump_cs_exists = fs::is_regular_file(dump_cs_p, ec);
    uint64_t dump_cs_bytes = dump_cs_exists ? fs::file_size(dump_cs_p, ec) : 0;

    if (dump_cs_exists && dump_cs_bytes > 0) {
        artifacts.success = true;
        artifacts.dump_cs_path = dump_cs_p.string();
        artifacts.dump_cs_size = dump_cs_bytes;
    }

    if (fs::is_regular_file(il2cpp_h_p, ec)) {
        artifacts.il2cpp_h_path = il2cpp_h_p.string();
        artifacts.il2cpp_h_size = fs::file_size(il2cpp_h_p, ec);
    } else if (fs::is_regular_file(structs_txt_p, ec)) {
        artifacts.il2cpp_h_path = structs_txt_p.string();
        artifacts.il2cpp_h_size = fs::file_size(structs_txt_p, ec);
    }

    if (fs::is_regular_file(script_json_p, ec)) {
        artifacts.script_json_path = script_json_p.string();
        artifacts.script_json_size = fs::file_size(script_json_p, ec);
    }

    if (fs::is_directory(dummy_dll_p, ec)) {
        artifacts.dummy_dll_dir = dummy_dll_p.string();
        for (const auto& entry : fs::directory_iterator(dummy_dll_p, ec)) {
            if (to_lower(entry.path().extension().string()) == ".dll") {
                artifacts.dummy_dll_count++;
            }
        }
    }

    if (artifacts.success) {
        if (progress_cb) progress_cb(100.0f, "Dump generated successfully!");
        if (!artifacts.script_json_path.empty()) {
            parse_script_json(artifacts.script_json_path, artifacts.parsed_types, artifacts.parsed_methods);
        }
    } else {
        bool saw_protected = false;
        std::string unsupported_version;
        std::string layout_mismatch;
        std::vector<std::string> error_snippets;
        for (const auto& l : artifacts.log_lines) {
            std::string low = to_lower(l);
            if (low.find("protected") != std::string::npos) {
                saw_protected = true;
            }
            if (layout_mismatch.empty() &&
                (low.find("unsupported layout") != std::string::npos ||
                 low.find("expected item size") != std::string::npos ||
                 low.find("not a valid metadata file") != std::string::npos)) {
                layout_mismatch = l;
            }
            if (unsupported_version.empty() &&
                low.find("not a supported version") != std::string::npos) {
                // e.g. "Metadata file supplied is not a supported version[39]."
                size_t open = l.find('[');
                size_t close = l.find(']', open == std::string::npos ? 0 : open);
                unsupported_version = (open != std::string::npos && close != std::string::npos && close > open)
                    ? l.substr(open + 1, close - open - 1)
                    : "?";
            }
            if (low.find("protected") != std::string::npos ||
                low.find("exception") != std::string::npos ||
                low.find("error") != std::string::npos) {
                if (error_snippets.size() < 4) {
                    error_snippets.push_back(l);
                }
            }
        }

        if (!unsupported_version.empty()) {
            artifacts.error_message =
                "Il2CppDumper engine \"" + fs::path(exe_path).filename().string() +
                "\" does not support metadata v" + unsupported_version +
                ". Put a v" + unsupported_version +
                "-capable build in tools/Il2CppDumper/v" + unsupported_version + "/ and retry.";
        } else if (!layout_mismatch.empty()) {
            std::string snippet = layout_mismatch;
            if (snippet.size() > 240) snippet = snippet.substr(0, 240) + "...";
            artifacts.error_message =
                "Il2CppDumper engine \"" + fs::path(exe_path).filename().string() +
                "\" cannot decode this metadata layout: " + snippet +
                "\nThis metadata version is newer than the engine's table definitions. "
                "Drop an engine build that supports it into tools/Il2CppDumper/v<version>/ and retry.";
        } else if (saw_protected) {
            artifacts.error_message =
                "Il2CppDumper could not read this libil2cpp.so (\"This file may be protected\"). "
                "Use Root Memory dump mode while the game is running, or try another ABI.";
        } else if (dump_cs_exists && dump_cs_bytes == 0) {
            artifacts.error_message = "Il2CppDumper produced an empty dump.cs (0 bytes).";
        } else {
            artifacts.error_message = "Il2CppDumper did not produce dump.cs (exit code " +
                                      std::to_string(process.get_exit_code()) + ").";
        }

        if (!error_snippets.empty()) {
            for (const auto& s : error_snippets) {
                artifacts.error_message += "\n" + s;
            }
        } else if (!artifacts.log_lines.empty()) {
            size_t start = artifacts.log_lines.size() > 3 ? artifacts.log_lines.size() - 3 : 0;
            for (size_t i = start; i < artifacts.log_lines.size(); ++i) {
                artifacts.error_message += "\n" + artifacts.log_lines[i];
            }
        }

        if (progress_cb) progress_cb(0.0f, "Il2CppDumper failed");
    }

    return artifacts;
}

std::vector<std::string> DumperRunner::list_dumper_candidates(const std::string& primary) {
    std::vector<std::string> candidates;
    auto add = [&candidates](const fs::path& p) {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec) || !looks_like_pe(p)) return;
        // Framework-dependent .NET builds are a tiny apphost that needs its managed
        // .dll beside it. Skip stray shims (e.g. "*.old-6.7.46.bak") that would only
        // fail with "The application to execute does not exist".
        const std::uintmax_t exe_size = fs::file_size(p, ec);
        if (!ec && exe_size < (2ull << 20)) {
            fs::path managed = p;
            managed.replace_extension(".dll");
            if (!fs::is_regular_file(managed, ec)) return;
        }
        std::string canon = fs::canonical(p, ec).string();
        if (ec || canon.empty()) canon = fs::absolute(p, ec).string();
        std::string low = to_lower(canon);
        for (const auto& existing : candidates) {
            if (to_lower(existing) == low) return;
        }
        candidates.push_back(canon);
    };

    add(primary);

    // Other engine builds shipped next to the configured one (e.g. *.bak backups).
    std::error_code ec;
    fs::path primary_p(primary);
    fs::path dir = primary_p.parent_path();
    std::string primary_name = to_lower(primary_p.filename().string());

    std::vector<std::pair<int, fs::path>> extras;
    if (!dir.empty() && fs::is_directory(dir, ec)) {
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            std::error_code entry_ec;
            if (entry.is_directory(entry_ec)) {
                // Engines can ship in a versioned subfolder (e.g. Il2CppDumper/v39/)
                // so newer metadata versions are usable without replacing the
                // default build. Tried right after the primary engine.
                std::vector<fs::path> nested;
                for (const auto& sub : fs::directory_iterator(entry.path(), entry_ec)) {
                    std::string sub_name = to_lower(sub.path().filename().string());
                    if (sub_name.find("il2cppdumper") == std::string::npos) continue;
                    if (to_lower(sub.path().extension().string()) != ".exe") continue;
                    nested.push_back(sub.path());
                }
                std::sort(nested.begin(), nested.end());
                if (!nested.empty()) extras.emplace_back(0, nested.front());
                continue;
            }
            std::string name = to_lower(entry.path().filename().string());
            if (name == primary_name) continue;
            if (name.find("il2cppdumper") == std::string::npos) continue;
            int rank = 4;
            if (name.size() > 4 && name.substr(name.size() - 4) == ".bak") rank = 1;
            else if (name.find("-x86") != std::string::npos) rank = 3;
            else if (name.size() > 4 && name.substr(name.size() - 4) == ".exe") rank = 2;
            extras.emplace_back(rank, entry.path());
        }
    }
    std::sort(extras.begin(), extras.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    for (const auto& extra : extras) add(extra.second);

    // Bound total work: a full run can take minutes per engine.
    constexpr size_t kMaxAttempts = 4;
    if (candidates.size() > kMaxAttempts) candidates.resize(kMaxAttempts);
    return candidates;
}

DumpArtifacts DumperRunner::run_dumper(
    const std::string& dump_dir,
    const std::string& custom_exe_path,
    RunnerLogCallback log_cb,
    RunnerProgressCallback progress_cb
) {
    std::string primary = locate_dumper_exe(custom_exe_path);
    if (primary.empty()) {
        DumpArtifacts artifacts;
        artifacts.error_message = "Il2CppDumper.exe not found in tools/Il2CppDumper.";
        return artifacts;
    }

    std::vector<std::string> candidates = list_dumper_candidates(primary);
    if (candidates.empty()) candidates.push_back(primary);

    DumpArtifacts best = run_dumper_once(dump_dir, candidates.front(), "CppDump", log_cb, progress_cb);
    std::string final_dir = best.output_dir;
    if (final_dir.empty()) {
        // Inputs missing or engine could not start: nothing to compare against.
        return best;
    }

    std::string best_dir = final_dir;
    int best_score = score_dump_attempt(best);
    bool best_usable = attempt_is_usable(best);
    std::vector<std::string> stray_dirs;

    for (size_t i = 1; i < candidates.size() && !best_usable; ++i) {
        std::string label = fs::path(candidates[i]).filename().string();
        if (log_cb) {
            log_cb("[BlueDump] Dumper output incomplete; retrying with alternate engine: " + label);
        }
        if (progress_cb) progress_cb(3.0f, "Retrying with alternate dumper: " + label);

        std::string subdir = "CppDump_try" + std::to_string(i);
        DumpArtifacts alt = run_dumper_once(dump_dir, candidates[i], subdir, log_cb, progress_cb);
        if (alt.output_dir.empty()) continue;

        int alt_score = score_dump_attempt(alt);
        bool alt_usable = attempt_is_usable(alt);

        bool better = (alt_usable && !best_usable) ||
                      (alt_usable == best_usable &&
                       (alt_score > best_score ||
                        (alt_score == best_score &&
                         error_rank(alt.error_message) > error_rank(best.error_message))));
        if (better) {
            if (best_dir != final_dir) stray_dirs.push_back(best_dir);
            best = std::move(alt);
            best_dir = best.output_dir;
            best_score = alt_score;
            best_usable = alt_usable;
            if (log_cb) log_cb("[BlueDump] Alternate engine " + label + " produced a better dump.");
        } else {
            stray_dirs.push_back(alt.output_dir);
        }
    }

    // Move the winning attempt into the standard CppDump location.
    std::error_code ec;
    if (best_dir != final_dir) {
        fs::remove_all(final_dir, ec);
        fs::rename(best_dir, final_dir, ec);
        if (ec) {
            fs::copy(best_dir, final_dir,
                     fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            if (ec) {
                best.error_message = "Alternate dumper succeeded in \"" + best_dir +
                                     "\" but could not be moved to \"" + final_dir + "\".";
                return best;
            }
        }
        auto rebase = [&](std::string& path) {
            if (!path.empty() && path.rfind(best_dir, 0) == 0) {
                path = final_dir + path.substr(best_dir.size());
            }
        };
        rebase(best.output_dir);
        rebase(best.dump_cs_path);
        rebase(best.il2cpp_h_path);
        rebase(best.script_json_path);
        rebase(best.dummy_dll_dir);
    }

    for (const auto& dir : stray_dirs) {
        if (dir != final_dir) fs::remove_all(dir, ec);
    }

    if (best_usable) {
        if (progress_cb) progress_cb(100.0f, "Dump generated successfully!");
        if (!best.script_json_path.empty()) {
            best.parsed_types.clear();
            best.parsed_methods.clear();
            parse_script_json(best.script_json_path, best.parsed_types, best.parsed_methods);
        }
    }
    return best;
}

bool DumperRunner::parse_script_json(
    const std::string& script_json_path,
    std::vector<Il2CppType>& out_types,
    std::vector<Il2CppMethod>& out_methods,
    size_t max_methods
) {
    std::ifstream file(script_json_path);
    if (!file.is_open()) return false;

    try {
        json root = json::parse(file);
        if (!root.contains("ScriptMethod") || !root["ScriptMethod"].is_array()) {
            return false;
        }

        const auto& method_arr = root["ScriptMethod"];
        out_methods.reserve(std::min(method_arr.size(), max_methods));

        std::unordered_map<std::string, size_t> type_map;

        for (const auto& item : method_arr) {
            if (out_methods.size() >= max_methods) break;

            Il2CppMethod m;
            if (item.contains("Address") && item["Address"].is_number()) {
                m.rva = item["Address"].get<uint64_t>();
            }
            if (item.contains("Name") && item["Name"].is_string()) {
                m.name = item["Name"].get<std::string>();
            }
            if (item.contains("Signature") && item["Signature"].is_string()) {
                m.signature = item["Signature"].get<std::string>();
            }
            if (item.contains("TypeSignature") && item["TypeSignature"].is_string()) {
                m.type_name = item["TypeSignature"].get<std::string>();
            }

            out_methods.push_back(m);

            if (!m.type_name.empty()) {
                if (!type_map.count(m.type_name)) {
                    Il2CppType t;
                    t.name = m.type_name;
                    auto dot = m.type_name.find_last_of('.');
                    if (dot != std::string::npos) {
                        t.namespace_name = m.type_name.substr(0, dot);
                    }
                    type_map[m.type_name] = out_types.size();
                    out_types.push_back(std::move(t));
                }
                out_types[type_map[m.type_name]].methods.push_back(m);
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<Il2CppMethod> DumperRunner::search_methods(
    const std::vector<Il2CppMethod>& all_methods,
    const std::string& query,
    size_t max_results
) {
    if (query.empty()) {
        std::vector<Il2CppMethod> res;
        size_t count = std::min(all_methods.size(), max_results);
        res.assign(all_methods.begin(), all_methods.begin() + count);
        return res;
    }

    std::string lq = to_lower(query);
    std::vector<Il2CppMethod> results;

    for (const auto& m : all_methods) {
        if (to_lower(m.name).find(lq) != std::string::npos ||
            to_lower(m.type_name).find(lq) != std::string::npos) {
            results.push_back(m);
            if (results.size() >= max_results) break;
        }
    }

    return results;
}

} // namespace bluedump::core
