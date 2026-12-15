#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bluedump::core {

/// Progress callback: fraction in [0.0f, 1.0f], human-readable status message.
using UpdaterProgressCallback = std::function<void(float fraction, const std::string& status)>;

// ============================================================================
//  Utility / Obfuscation Helpers
// ============================================================================

/// Returns true if an identifier looks like an IL2CPP obfuscation blob (ALL-CAPS 8+ A-Z).
/// Handles dot-qualified nested names by checking if any segment is obfuscated.
bool is_obfuscated_name(std::string_view name);

/// Returns true if a type name is a known stable engine / Unity / BCL / semantic game type.
bool is_stable_type(std::string_view ftype);

/// Replaces ALL-CAPS 8+ obfuscated identifier tokens inside a type string with "<OBF>",
/// preserving generics, arrays, pointers, and nested qualifiers (e.g. List<<OBF>>, Player.<OBF>).
std::string normalize_type(std::string_view ftype);

/// Ordered Longest-Common-Subsequence ratio in [0.0, 1.0].
double lcs_ratio(const std::vector<std::string>& a, const std::vector<std::string>& b);

/// Formats an integer offset as uppercase C++ hex literal (e.g. "0x44C", "0xC", "0x0").
std::string format_hex(uint64_t val);

/// Parses a hex string ("0x44C", "44C") into uint64_t.
std::optional<uint64_t> parse_hex_offset(std::string_view s);

// ============================================================================
//  DumpCsParser
// ============================================================================

struct ParsedField {
    std::string name;
    std::string type;
    std::string normalized_type;
    std::string offset_hex;
    uint32_t offset = 0;
    int line = 0;
    bool is_backing = false;
    bool is_static = false;
    bool is_const = false;
    bool is_obfuscated = false;
};

struct ParsedMethodLoc {
    uint64_t rva = 0;
    uint64_t file_offset = 0;
    std::string signature;
    bool is_static = false;
};

struct ParsedClass {
    size_t id = 0;
    std::string name;            // e.g. "Player", "PlayerNetwork.HHCBNAPCKHF"
    std::string short_name;      // e.g. "HHCBNAPCKHF"
    std::string namespace_name;  // e.g. "COW" (empty if global)
    std::string full_name;       // e.g. "COW.GameFacade" or name
    std::string kind = "class";  // "class", "struct", "interface", "enum"
    std::string base_class;      // immediate base class (generics stripped)
    int type_def_index = -1;
    int start_line = 0;
    std::vector<ParsedField> fields;
    std::unordered_map<std::string, size_t> field_index_by_name;
    std::vector<ParsedMethodLoc> static_methods;
};

struct OrderedField {
    uint32_t offset = 0;
    std::string name;
    std::string type;
    std::string normalized_type;
    std::string offset_hex;
    std::string declared_in;
    bool is_obfuscated = false;
    bool is_backing = false;
};

class DumpCsParser {
public:
    DumpCsParser() = default;

    /// Parse an Il2CppDumper dump.cs file.
    /// Supports class, struct, interface, enum boundaries (no enum/interface bleed),
    /// nested generic/comma types, backing fields, and TypeDefIndex indexing.
    bool parse(const std::string& filepath, UpdaterProgressCallback progress_cb = nullptr);

    void clear();

    bool is_parsed() const { return !m_classes.empty(); }
    int pointer_size() const { return m_pointer_size; }
    size_t class_count() const { return m_classes.size(); }
    size_t field_count() const { return m_total_fields; }
    const std::vector<std::string>& errors() const { return m_errors; }
    const std::vector<ParsedClass>& classes() const { return m_classes; }

    /// Resolve a class by exact name, full namespace.name, or unique short name.
    const ParsedClass* find_class(const std::string& class_name) const;
    const ParsedClass* find_class_by_typedef(int type_def_index) const;
    std::vector<const ParsedClass*> find_classes_by_name(const std::string& name) const;

    /// Find a field's hex offset in class_name (optionally walking base classes).
    std::optional<std::string> find_field_offset(
        const std::string& class_name,
        const std::string& field_name,
        bool walk_inheritance = false,
        std::string* out_found_class = nullptr
    ) const;

    /// Search globally for an obfuscated field name; returns (class_name, field).
    std::optional<std::pair<std::string, ParsedField>> find_obfuscated_field(
        const std::string& obf_name
    ) const;

    /// Resolve instance fields (excluding static/const) walking base classes,
    /// preserving all fields even when two share an offset, stably ordered by offset.
    const std::vector<OrderedField>& resolve_ordered_fields(const std::string& class_name) const;
    const std::vector<OrderedField>& resolve_ordered_fields_by_id(size_t class_id) const;

    /// Return ordered fields within +/- radius bytes of target_offset.
    std::vector<OrderedField> get_fields_near_offset(
        const std::string& class_name,
        uint32_t target_offset,
        uint32_t radius = 0x20
    ) const;

private:
    const ParsedClass* resolve_base_class(const ParsedClass& cls) const;
    void build_ordered_fields_recursive(
        size_t class_id,
        std::vector<bool>& visited,
        std::vector<OrderedField>& out
    ) const;

    std::vector<ParsedClass> m_classes;
    int m_pointer_size = 4;
    std::unordered_map<int, size_t> m_by_typedef_index;
    std::unordered_map<std::string, std::vector<size_t>> m_by_name;
    mutable std::unordered_map<size_t, std::vector<OrderedField>> m_ordered_cache;
    std::vector<std::string> m_errors;
    size_t m_total_fields = 0;

    static const std::vector<OrderedField> s_empty_ordered;
};

// ============================================================================
//  ScriptJsonParser (InitBase & ScriptMetadata lookup)
// ============================================================================

struct ScriptMetadataEntry {
    uint64_t address = 0;
    std::string name;
    std::string signature;
};

struct ScriptJsonResult {
    bool loaded = false;
    std::string path;
    size_t metadata_count = 0;
    std::optional<uint64_t> init_base_address;
    std::string init_base_symbol;
    std::string error;
    std::vector<ScriptMetadataEntry> metadata;
};

class ScriptJsonParser {
public:
    /// Streaming SAX parse of Il2CppDumper script.json using nlohmann::json.
    /// Extracts ScriptMetadata entries and automatically resolves InitBase
    /// (default: "COW.GameFacade_TypeInfo", with GameFacade fallback matching).
    static ScriptJsonResult parse(
        const std::string& script_json_path,
        const std::string& init_base_symbol = "COW.GameFacade_TypeInfo",
        UpdaterProgressCallback progress_cb = nullptr
    );

    static std::optional<ScriptMetadataEntry> find_entry(
        const ScriptJsonResult& data,
        const std::string& exact_name
    );

    static std::vector<ScriptMetadataEntry> search_entries(
        const ScriptJsonResult& data,
        const std::string& query,
        size_t max_results = 100
    );
};

// ============================================================================
//  Obfuscation-Invariant Fingerprinting
// ============================================================================

struct OwnerSigEntry {
    uint32_t offset = 0;
    std::string type;
    std::string normalized_type;
};

struct Fingerprint {
    static constexpr int WINDOW = 6;

    std::string field_key;             // e.g. "Camera::CamTransform"
    std::string owner_class;           // class name in learned dump
    std::string owner_kind = "class";
    uint32_t target_offset = 0;
    std::string field_type;
    std::string normalized_field_type;
    std::string known_name;            // non-obf field name, or empty
    std::vector<std::string> neighbor_types;
    std::string anchor_name;
    std::string anchor_type;
    int64_t anchor_delta = 0;
    bool has_anchor = false;
    std::string run_type;
    int run_ordinal = 0;
    int run_len = 0;
    bool owner_is_obf = false;
    std::vector<OwnerSigEntry> owner_sig;
    size_t owner_field_count = 0;
    int learned_ptr_size = 4;
    int anchor_idx_delta = 0;
    double relative_pos = 0.0;
};

struct FingerprintCandidate {
    std::string offset_hex;
    uint32_t offset = 0;
    std::string field_name;
    std::string field_type;
    double score = 0.0;
    std::string reason;
};

struct FingerprintMatchResult {
    bool found = false;
    std::string offset_hex;
    uint32_t offset = 0;
    double confidence = 0.0;
    std::string source = "FP";
    std::string resolved_owner;
    double owner_score = 0.0;
    std::string reason;
    std::vector<FingerprintCandidate> candidates;
};

struct MappingEntry {
    std::string category;
    std::string field_name;
    std::string offset;        // baseline hex, e.g. "0x50"
    std::string obf;           // obfuscated field name (empty if none)
    std::string type;          // "const", "ptr", "bool", "float", "Vector3", etc.
    std::string target_class;  // owner class name
    std::string real_field;    // optional fallback un-obfuscated field name
    std::string note;
    bool skip_verify = false;
};

class FingerprintLearner {
public:
    FingerprintLearner() = default;

    /// Learn fingerprints from an old known-good dump.cs for all eligible mappings.
    std::unordered_map<std::string, Fingerprint> learn(
        const std::string& old_dump_path,
        const std::vector<MappingEntry>& mappings,
        UpdaterProgressCallback progress_cb = nullptr
    );

    /// Learn fingerprints using an already-parsed DumpCsParser.
    std::unordered_map<std::string, Fingerprint> learn_from_parser(
        const DumpCsParser& parser,
        const std::vector<MappingEntry>& mappings
    );

private:
    std::optional<Fingerprint> learn_one(
        const DumpCsParser& parser,
        const MappingEntry& entry
    );
};

class FingerprintMatcher {
public:
    FingerprintMatcher() = default;

    bool parse_new(const std::string& new_dump_path, UpdaterProgressCallback progress_cb = nullptr);
    void set_parser(const DumpCsParser* external_parser);

    const DumpCsParser& parser() const;

    FingerprintMatchResult match_one(const Fingerprint& fp);
    std::unordered_map<std::string, FingerprintMatchResult> match_all(
        const std::unordered_map<std::string, Fingerprint>& fingerprints,
        UpdaterProgressCallback progress_cb = nullptr
    );

    void clear_owner_cache() { m_owner_cache.clear(); }

private:
    std::pair<std::string, double> resolve_owner(const Fingerprint& fp);
    std::pair<double, std::string> score_candidate(
        const Fingerprint& fp,
        const std::vector<OrderedField>& ordered,
        size_t idx,
        double* out_type_score = nullptr
    ) const;

    DumpCsParser m_owned_parser;
    const DumpCsParser* m_external_parser = nullptr;
    std::unordered_map<std::string, std::pair<std::string, double>> m_owner_cache;
};

// ============================================================================
//  OffsetUpdater (Complete Hybrid Engine + Mappings + Code/Report Generators)
// ============================================================================

enum class AnalyzeStatus {
    Ok,
    Changed,
    NotFound,
    Skip
};

enum class HybridStatus {
    High,
    Mid,
    Low,
    Miss
};

struct OffsetResultRow {
    std::string key;            // "Category::FieldName"
    std::string category;
    std::string field_name;
    std::string old_offset;     // baseline hex
    std::string new_offset;     // resolved hex (empty if not found)
    std::string obf_name;
    std::string target_class;
    std::string resolved_class;
    std::string note;

    AnalyzeStatus analyze_status = AnalyzeStatus::NotFound;
    HybridStatus hybrid_status = HybridStatus::Miss;
    double confidence = 0.0;
    std::string source = "-";   // "NAME", "FP", "SCRIPT", "-"
    std::string reason;
    bool moved = false;
    bool user_overridden = false;
    std::vector<FingerprintCandidate> candidates;

    /// Returns new_offset when valid, otherwise falls back to old_offset (never "???").
    std::string effective_offset(bool require_high_conf = false) const;
};

struct AnalysisSummary {
    size_t total = 0;
    size_t ok = 0;
    size_t changed = 0;
    size_t not_found = 0;
    size_t skip = 0;

    size_t name_hits = 0;
    size_t fp_hits = 0;
    size_t script_hits = 0;
    size_t high = 0;
    size_t mid = 0;
    size_t low = 0;
    size_t miss = 0;
    size_t moved = 0;
};

class OffsetUpdater {
public:
    static constexpr double HIGH_CONF = 0.90;
    static constexpr double MID_CONF  = 0.60;

    OffsetUpdater();

    // ---- Mappings Management ----
    void reset_default_mappings();
    static std::vector<MappingEntry> default_mappings();

    const std::vector<MappingEntry>& mappings() const { return m_mappings; }
    std::vector<std::string> categories() const;
    const MappingEntry* find_mapping(const std::string& category, const std::string& field_name) const;

    bool add_mapping(const MappingEntry& entry);
    bool update_mapping(const std::string& category, const std::string& field_name, const MappingEntry& updated);
    bool remove_mapping(const std::string& category, const std::string& field_name);

    bool load_mappings_json(const std::string& path, std::string* out_error = nullptr);
    bool save_mappings_json(const std::string& path, std::string* out_error = nullptr) const;

    // ---- Fingerprints ----
    size_t learn_fingerprints(
        const std::string& old_dump_path,
        UpdaterProgressCallback progress_cb = nullptr
    );
    bool save_fingerprints(const std::string& path, std::string* out_error = nullptr) const;
    bool load_fingerprints(const std::string& path, std::string* out_error = nullptr);

    size_t fingerprint_count() const { return m_fingerprints.size(); }
    const std::unordered_map<std::string, Fingerprint>& fingerprints() const { return m_fingerprints; }

    // ---- Analysis & Hybrid Scan ----
    void set_init_base_symbol(const std::string& symbol) { m_init_base_symbol = symbol; }
    const std::string& init_base_symbol() const { return m_init_base_symbol; }
    void set_libil2cpp_path(const std::string& path) { m_libil2cpp_path = path; }
    const std::string& libil2cpp_path() const { return m_libil2cpp_path; }

    /// Standard analysis: exact name + inheritance fallback + optional script.json InitBase.
    /// If script_json_path is empty, auto-checks for script.json next to dump_cs_path.
    bool analyze(
        const std::string& dump_cs_path,
        const std::string& script_json_path = "",
        UpdaterProgressCallback progress_cb = nullptr
    );

    /// Hybrid scan: exact obf name (with inheritance) -> fingerprint fallback -> script.json InitBase.
    bool hybrid_scan(
        const std::string& new_dump_path,
        const std::string& script_json_path = "",
        UpdaterProgressCallback progress_cb = nullptr
    );

    /// Allows UI candidate picker to override a field's chosen offset before generating headers.
    bool override_result_offset(
        const std::string& field_key,
        const std::string& new_offset_hex,
        const std::string& note = "manual override"
    );

    const std::vector<OffsetResultRow>& results() const { return m_results; }
    const OffsetResultRow* find_result(const std::string& field_key) const;
    AnalysisSummary summary() const;

    bool last_run_was_hybrid() const { return m_last_was_hybrid; }
    const ScriptJsonResult& last_script_json() const { return m_script_json; }
    const DumpCsParser& parser() const { return m_parser; }
    const std::vector<std::string>& warnings() const { return m_warnings; }

    // ---- Output Generators (always valid compilable C++, never emits "???") ----
    std::string generate_offsets_h_text(bool hybrid_mode = false) const;
    std::string generate_bones_h_text(bool hybrid_mode = false) const;
    std::string generate_report_text(bool hybrid_mode = false) const;
    std::string generate_changed_only_text() const;

    bool write_offsets_h(const std::string& output_path, bool hybrid_mode = false, std::string* out_error = nullptr) const;
    bool write_bones_h(const std::string& output_path, bool hybrid_mode = false, std::string* out_error = nullptr) const;
    bool write_report(const std::string& output_path, bool hybrid_mode = false, std::string* out_error = nullptr) const;

private:
    std::string resolve_script_json_path(const std::string& dump_cs_path, const std::string& explicit_path) const;
    std::string resolve_libil2cpp_path(const std::string& dump_cs_path) const;
    std::optional<uint64_t> resolve_init_base_from_binary(
        const std::string& dump_cs_path,
        std::string* out_method_desc = nullptr
    ) const;
    void maybe_load_script_json(const std::string& dump_cs_path, const std::string& explicit_path, UpdaterProgressCallback progress_cb);
    std::optional<std::pair<std::string, std::string>> find_mapping_field_in_parser(const MappingEntry& entry) const;

    std::vector<MappingEntry> m_mappings;
    DumpCsParser m_parser;
    ScriptJsonResult m_script_json;
    std::string m_init_base_symbol = "COW.GameFacade_TypeInfo";
    std::string m_libil2cpp_path;
    std::string m_last_dump_path;
    std::string m_last_old_dump_path;
    bool m_last_was_hybrid = false;

    std::unordered_map<std::string, Fingerprint> m_fingerprints;
    std::vector<OffsetResultRow> m_results;
    std::unordered_map<std::string, size_t> m_result_index;
    std::vector<std::string> m_warnings;
};

} // namespace bluedump::core
