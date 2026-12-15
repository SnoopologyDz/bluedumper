#include "offset_updater.hpp"
#include "../../vendor/json/json.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace bluedump::core {

namespace {

fs::path to_fs_path(const std::string& utf8_path) {
    return fs::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(utf8_path.data()), utf8_path.size()));
}

std::string trim_sv(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && (sv[start] == ' ' || sv[start] == '\t' || sv[start] == '\r' || sv[start] == '\n')) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start && (sv[end - 1] == ' ' || sv[end - 1] == '\t' || sv[end - 1] == '\r' || sv[end - 1] == '\n')) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

std::string_view trim_view(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string to_lower_str(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool is_pure_obf_token(std::string_view tok) {
    if (tok.size() < 8) return false;
    for (unsigned char c : tok) {
        if (c < 'A' || c > 'Z') return false;
    }
    return true;
}

bool is_ident_char(unsigned char c) {
    return std::isalnum(c) || c == '_';
}

std::string current_timestamp() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_val{};
#ifdef _WIN32
    localtime_s(&tm_val, &t);
#else
    localtime_r(&t, &tm_val);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_val);
    return std::string(buf);
}

bool is_type_modifier(std::string_view tok) {
    return tok == "public" || tok == "private" || tok == "protected" || tok == "internal" ||
           tok == "abstract" || tok == "sealed" || tok == "static" || tok == "partial" ||
           tok == "readonly" || tok == "ref" || tok == "unsafe" || tok == "new";
}

bool is_visibility_modifier(std::string_view tok) {
    return tok == "public" || tok == "private" || tok == "protected" || tok == "internal";
}

bool is_field_modifier(std::string_view tok) {
    return is_visibility_modifier(tok) ||
           tok == "static" || tok == "readonly" || tok == "volatile" ||
           tok == "const" || tok == "new" || tok == "unsafe" ||
           tok == "fixed" || tok == "ref" || tok == "required";
}

bool is_type_keyword(std::string_view tok) {
    return tok == "class" || tok == "struct" || tok == "interface" || tok == "enum";
}

std::string strip_generic_args(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    int depth = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '<') {
            // Preserve compiler-generated "<>c..." names when '<' is at start or right after '.'
            bool is_compiler_gen = (i + 1 < s.size() && s[i + 1] == '>') &&
                                   (i == 0 || s[i - 1] == '.');
            if (!is_compiler_gen) {
                ++depth;
                continue;
            }
        } else if (c == '>' && depth > 0) {
            --depth;
            continue;
        }
        if (depth == 0) {
            out.push_back(c);
        }
    }
    return trim_sv(out);
}

bool type_matches_flexible(std::string_view actual_type, std::string_view expected_type) {
    if (actual_type.empty() || expected_type.empty()) return false;
    std::string actual = to_lower_str(actual_type);
    std::string expected = to_lower_str(expected_type);

    if (actual.find(expected) != std::string::npos) return true;

    struct AliasPair { const char* key; const char* aliases[3]; };
    static constexpr AliasPair kAliases[] = {
        {"bool",   {"boolean", "bit", nullptr}},
        {"int",    {"int32", "integer", nullptr}},
        {"uint",   {"uint32", "unsigned", nullptr}},
        {"float",  {"single", "float", nullptr}},
        {"string", {"string", "il2cpp", nullptr}},
        {"ptr",    {"pointer", "intptr", "uintptr"}},
    };

    for (const auto& entry : kAliases) {
        if (expected == entry.key) {
            for (const char* a : entry.aliases) {
                if (a && actual.find(a) != std::string::npos) return true;
            }
        }
    }
    return false;
}

std::string json_string_or(const json& j, const char* key, const std::string& def = "") {
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return def;
    if (it->is_string()) return it->get<std::string>();
    return def;
}

} // namespace

// ============================================================================
//  Utility / Obfuscation Helpers
// ============================================================================

bool is_obfuscated_name(std::string_view name) {
    if (name.empty()) return true;
    size_t start = 0;
    while (start < name.size()) {
        size_t dot = name.find('.', start);
        std::string_view seg = (dot == std::string_view::npos)
                                   ? name.substr(start)
                                   : name.substr(start, dot - start);
        if (is_pure_obf_token(seg)) {
            return true;
        }
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    return false;
}

bool is_stable_type(std::string_view ftype) {
    if (ftype.empty()) return false;

    static constexpr std::string_view kHints[] = {
        "Transform", "Camera", "Collider", "Vector3", "Vector2", "Quaternion",
        "GameObject", "NavMeshAgent", "ITransformNode", "PlayerAttributes",
        "AvatarManager", "MonoBehaviour", "Animator", "Rigidbody", "Renderer",
        "AudioResource", "Coroutine", "Dictionary", "List", "HashSet",
        "LazyDictionary", "ResourceID", "IPRIDataPool", "UMAData", "ShadowStateBase",
        "string", "bool", "float", "int", "uint",
        "byte", "long", "ulong", "short", "double",
        "Single", "Int32", "UInt32", "Boolean", "String", "Byte"
    };

    std::string stripped = strip_generic_args(ftype);
    // Strip trailing [] or *
    while (!stripped.empty() && (stripped.back() == ']' || stripped.back() == '[' || stripped.back() == '*')) {
        stripped.pop_back();
    }
    auto dot = stripped.rfind('.');
    std::string_view base = (dot != std::string::npos)
                                ? std::string_view(stripped).substr(dot + 1)
                                : std::string_view(stripped);

    for (std::string_view hint : kHints) {
        if (base == hint || ftype.starts_with(hint) || ftype.find(hint) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

std::string normalize_type(std::string_view ftype) {
    if (ftype.empty()) return {};
    std::string out;
    out.reserve(ftype.size());

    size_t i = 0;
    while (i < ftype.size()) {
        unsigned char c = static_cast<unsigned char>(ftype[i]);
        if (is_ident_char(c)) {
            size_t j = i + 1;
            while (j < ftype.size() && is_ident_char(static_cast<unsigned char>(ftype[j]))) {
                ++j;
            }
            std::string_view tok = ftype.substr(i, j - i);
            if (is_pure_obf_token(tok)) {
                out += "<OBF>";
            } else {
                out.append(tok);
            }
            i = j;
        } else {
            out.push_back(static_cast<char>(c));
            ++i;
        }
    }
    return out;
}

double lcs_ratio(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.empty() || b.empty()) return 0.0;
    const size_t n = a.size();
    const size_t m = b.size();
    std::vector<size_t> prev(m + 1, 0), curr(m + 1, 0);
    for (size_t i = 0; i < n; ++i) {
        std::fill(curr.begin(), curr.end(), 0);
        for (size_t j = 0; j < m; ++j) {
            if (a[i] == b[j]) {
                curr[j + 1] = prev[j] + 1;
            } else {
                curr[j + 1] = std::max(prev[j + 1], curr[j]);
            }
        }
        prev.swap(curr);
    }
    return static_cast<double>(prev[m]) / static_cast<double>(std::max(n, m));
}

std::string format_hex(uint64_t val) {
    std::ostringstream ss;
    ss << "0x" << std::hex << std::uppercase << val;
    return ss.str();
}

std::optional<uint64_t> parse_hex_offset(std::string_view s) {
    s = trim_view(s);
    if (s.empty()) return std::nullopt;
    if (s.starts_with("0x") || s.starts_with("0X")) {
        s.remove_prefix(2);
    }
    if (s.empty()) return std::nullopt;
    uint64_t val = 0;
    for (unsigned char c : s) {
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F') digit = 10 + (c - 'A');
        else return std::nullopt;
        val = (val << 4) | digit;
    }
    return val;
}

// ============================================================================
//  DumpCsParser
// ============================================================================

const std::vector<OrderedField> DumpCsParser::s_empty_ordered;

namespace {

struct TypeHeaderParse {
    bool valid = false;
    std::string name;
    std::string short_name;
    std::string kind;
    std::string base_class;
    int type_def_index = -1;
};

TypeHeaderParse parse_type_header(std::string_view line) {
    TypeHeaderParse res;
    std::string_view s = trim_view(line);
    if (s.empty() || s.starts_with("//") || s.starts_with("[") || s.starts_with("/*") || s.starts_with("*")) {
        return res;
    }
    if (s.back() == ';') return res;

    // Quick reject for method signatures (check '(' before any "//")
    auto comment_pos = s.find("//");
    std::string_view code_part = (comment_pos == std::string_view::npos) ? s : trim_view(s.substr(0, comment_pos));
    if (code_part.find('(') != std::string_view::npos) {
        return res;
    }

    // Parse TypeDefIndex if present
    if (comment_pos != std::string_view::npos) {
        std::string_view comment = s.substr(comment_pos);
        auto tdi = comment.find("TypeDefIndex:");
        if (tdi != std::string_view::npos) {
            std::string_view num_sv = trim_view(comment.substr(tdi + 13));
            int val = 0;
            bool any = false;
            for (unsigned char c : num_sv) {
                if (c >= '0' && c <= '9') {
                    val = val * 10 + (c - '0');
                    any = true;
                } else {
                    break;
                }
            }
            if (any) res.type_def_index = val;
        }
    }

    // Scan leading modifiers
    size_t pos = 0;
    bool saw_modifier = false;
    std::string_view found_kind;

    while (pos < code_part.size()) {
        while (pos < code_part.size() && (code_part[pos] == ' ' || code_part[pos] == '\t')) ++pos;
        if (pos >= code_part.size()) break;

        size_t end = pos;
        while (end < code_part.size() && code_part[end] != ' ' && code_part[end] != '\t' &&
               code_part[end] != ':' && code_part[end] != '{') {
            ++end;
        }
        std::string_view tok = code_part.substr(pos, end - pos);
        if (is_type_keyword(tok)) {
            found_kind = tok;
            pos = end;
            break;
        }
        if (is_type_modifier(tok)) {
            saw_modifier = true;
            pos = end;
            continue;
        }
        return res; // unexpected token before class/struct/interface/enum
    }

    if (found_kind.empty()) return res;
    if (!saw_modifier && res.type_def_index < 0) return res;

    // Skip whitespace before type name
    while (pos < code_part.size() && (code_part[pos] == ' ' || code_part[pos] == '\t')) ++pos;
    if (pos >= code_part.size()) return res;

    // Extract type name (respecting <...> so spaces inside generic params don't split prematurely)
    size_t name_start = pos;
    int angle = 0;
    while (pos < code_part.size()) {
        char c = code_part[pos];
        if (c == '<') {
            bool is_anon = (pos + 1 < code_part.size() && code_part[pos + 1] == '>');
            if (!is_anon) ++angle;
        } else if (c == '>' && angle > 0) {
            --angle;
        } else if (angle == 0 && (c == ' ' || c == '\t' || c == ':' || c == '{')) {
            break;
        }
        ++pos;
    }

    std::string raw_name = trim_sv(code_part.substr(name_start, pos - name_start));
    if (raw_name.empty()) return res;

    res.name = strip_generic_args(raw_name);
    if (res.name.empty()) res.name = raw_name;
    auto dot = res.name.rfind('.');
    res.short_name = (dot != std::string::npos) ? res.name.substr(dot + 1) : res.name;
    res.kind = std::string(found_kind);

    // Check inheritance list after ':'
    while (pos < code_part.size() && (code_part[pos] == ' ' || code_part[pos] == '\t')) ++pos;
    if (pos < code_part.size() && code_part[pos] == ':') {
        ++pos;
        std::string_view base_list = trim_view(code_part.substr(pos));
        // Strip trailing '{' if inline
        auto brace = base_list.find('{');
        if (brace != std::string_view::npos) {
            base_list = trim_view(base_list.substr(0, brace));
        }
        // Take first base before ',' at angle_depth 0
        int b_angle = 0;
        size_t comma = base_list.size();
        for (size_t i = 0; i < base_list.size(); ++i) {
            char c = base_list[i];
            if (c == '<') ++b_angle;
            else if (c == '>' && b_angle > 0) --b_angle;
            else if (c == ',' && b_angle == 0) {
                comma = i;
                break;
            }
        }
        std::string first_base = strip_generic_args(base_list.substr(0, comma));
        if (!first_base.empty()) {
            res.base_class = std::move(first_base);
        }
    }

    res.valid = true;
    return res;
}

bool parse_field_line(std::string_view line, int line_num, ParsedField& out) {
    std::string_view s = trim_view(line);
    if (s.empty() || s.starts_with("//") || s.starts_with("[") || s.starts_with("/*") || s.starts_with("*")) {
        return false;
    }

    // Locate terminating ';' outside string literals
    size_t semi = std::string_view::npos;
    bool in_quotes = false;
    bool escaped = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (c == '\\' && in_quotes) {
            escaped = true;
            continue;
        }
        if (c == '"') {
            in_quotes = !in_quotes;
            continue;
        }
        if (!in_quotes && c == ';') {
            semi = i;
            break;
        }
    }
    if (semi == std::string_view::npos) return false;

    // Extract offset from trailing comment: "; // 0x18"
    std::string_view after_semi = trim_view(s.substr(semi + 1));
    auto slash = after_semi.find("//");
    if (slash == std::string_view::npos) return false;
    std::string_view comment = trim_view(after_semi.substr(slash + 2));

    // Find 0x... token in comment
    std::string_view hex_tok;
    for (size_t i = 0; i + 2 < comment.size(); ++i) {
        if (comment[i] == '0' && (comment[i + 1] == 'x' || comment[i + 1] == 'X')) {
            size_t j = i + 2;
            while (j < comment.size() && std::isxdigit(static_cast<unsigned char>(comment[j]))) {
                ++j;
            }
            if (j > i + 2) {
                hex_tok = comment.substr(i, j - i);
                break;
            }
        }
    }
    if (hex_tok.empty()) return false;

    auto parsed_off = parse_hex_offset(hex_tok);
    if (!parsed_off.has_value()) return false;

    // Declaration before ';' (and before '=' at angle depth 0 outside quotes)
    std::string_view decl = trim_view(s.substr(0, semi));
    int eq_angle = 0;
    bool eq_quotes = false;
    bool eq_esc = false;
    for (size_t i = 0; i < decl.size(); ++i) {
        char c = decl[i];
        if (eq_esc) { eq_esc = false; continue; }
        if (c == '\\' && eq_quotes) { eq_esc = true; continue; }
        if (c == '"') { eq_quotes = !eq_quotes; continue; }
        if (eq_quotes) continue;
        if (c == '<') ++eq_angle;
        else if (c == '>' && eq_angle > 0) --eq_angle;
        else if (c == '=' && eq_angle == 0) {
            decl = trim_view(decl.substr(0, i));
            break;
        }
    }

    // Consume modifiers from the left
    size_t pos = 0;
    bool saw_visibility = false;
    bool is_static = false;
    bool is_const = false;

    while (pos < decl.size()) {
        while (pos < decl.size() && (decl[pos] == ' ' || decl[pos] == '\t')) ++pos;
        size_t end = pos;
        while (end < decl.size() && decl[end] != ' ' && decl[end] != '\t') ++end;
        std::string_view tok = decl.substr(pos, end - pos);
        if (is_field_modifier(tok)) {
            if (is_visibility_modifier(tok)) saw_visibility = true;
            if (tok == "static") is_static = true;
            if (tok == "const") is_const = true;
            pos = end;
        } else {
            break;
        }
    }
    if (!saw_visibility) return false;

    std::string_view type_and_name = trim_view(decl.substr(pos));
    if (type_and_name.empty()) return false;

    // Split <type> <name> at the LAST whitespace where angle_depth == 0 && bracket_depth == 0
    int angle_depth = 0;
    int bracket_depth = 0;
    size_t split_ws = std::string_view::npos;
    for (size_t i = 0; i < type_and_name.size(); ++i) {
        char c = type_and_name[i];
        if (c == '<') {
            ++angle_depth;
        } else if (c == '>' && angle_depth > 0) {
            --angle_depth;
        } else if (c == '[') {
            ++bracket_depth;
        } else if (c == ']' && bracket_depth > 0) {
            --bracket_depth;
        } else if ((c == ' ' || c == '\t') && angle_depth == 0 && bracket_depth == 0) {
            split_ws = i;
        }
    }

    // Special case: if field name itself is `<Name>k__BackingField`, angle_depth returned to 0 at '>',
    // so split_ws correctly points to the space BEFORE `<Name>k__BackingField`!
    if (split_ws == std::string_view::npos) return false;

    std::string_view raw_type = trim_view(type_and_name.substr(0, split_ws));
    std::string_view raw_name = trim_view(type_and_name.substr(split_ws + 1));
    if (raw_type.empty() || raw_name.empty()) return false;

    bool is_backing = false;
    std::string final_name;

    constexpr std::string_view kBackingSuffix = ">k__BackingField";
    constexpr std::string_view kFixedSuffix = ">e__FixedBuffer";
    if (raw_name.size() > kBackingSuffix.size() + 1 &&
        raw_name.front() == '<' &&
        raw_name.ends_with(kBackingSuffix)) {
        final_name = std::string(raw_name.substr(1, raw_name.size() - 1 - kBackingSuffix.size()));
        is_backing = true;
    } else if (raw_name.size() > kFixedSuffix.size() + 1 &&
               raw_name.front() == '<' &&
               raw_name.ends_with(kFixedSuffix)) {
        final_name = std::string(raw_name.substr(1, raw_name.size() - 1 - kFixedSuffix.size()));
    } else {
        // Strip trailing [N] if fixed array syntax
        auto br = raw_name.find('[');
        if (br != std::string_view::npos) {
            raw_name = raw_name.substr(0, br);
        }
        final_name = std::string(raw_name);
    }

    if (final_name.empty()) return false;

    out.name = std::move(final_name);
    out.type = std::string(raw_type);
    out.normalized_type = normalize_type(out.type);
    out.offset = static_cast<uint32_t>(*parsed_off);
    out.offset_hex = format_hex(out.offset);
    out.line = line_num;
    out.is_backing = is_backing;
    out.is_static = is_static;
    out.is_const = is_const;
    out.is_obfuscated = is_obfuscated_name(out.name);
    return true;
}

} // namespace

void DumpCsParser::clear() {
    m_classes.clear();
    m_by_typedef_index.clear();
    m_by_name.clear();
    m_ordered_cache.clear();
    m_errors.clear();
    m_total_fields = 0;
    m_pointer_size = 4;
}

bool DumpCsParser::parse(const std::string& filepath, UpdaterProgressCallback progress_cb) {
    clear();

    if (progress_cb) progress_cb(0.02f, "Reading dump.cs...");

    std::ifstream file(to_fs_path(filepath), std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        m_errors.push_back("Failed to open dump.cs: " + filepath);
        return false;
    }

    std::streamsize file_size = file.tellg();
    if (file_size <= 0) {
        m_errors.push_back("dump.cs is empty: " + filepath);
        return false;
    }
    file.seekg(0, std::ios::beg);

    std::string content;
    content.resize(static_cast<size_t>(file_size));
    if (!file.read(content.data(), file_size)) {
        m_errors.push_back("Failed to read dump.cs: " + filepath);
        return false;
    }
    file.close();

    // Detect 64-bit vs 32-bit dump directly from VA: 0x... (any VA > 8 hex digits is 64-bit)
    {
        size_t scan_pos = 0;
        for (int checks = 0; checks < 16; ++checks) {
            size_t vp = content.find("VA: 0x", scan_pos);
            if (vp == std::string::npos) break;
            size_t hx = vp + 6;
            size_t hlen = 0;
            while (hx + hlen < content.size() &&
                   std::isxdigit(static_cast<unsigned char>(content[hx + hlen]))) {
                ++hlen;
            }
            if (hlen > 8) {
                m_pointer_size = 8;
                break;
            }
            scan_pos = hx + hlen;
        }
    }

    // Reserve roughly to minimize reallocations on 80MB dumps
    m_classes.reserve(static_cast<size_t>(file_size) / 2000 + 256);

    if (progress_cb) progress_cb(0.10f, "Parsing types and fields...");

    const char* data = content.data();
    const size_t total_len = content.size();
    size_t pos = 0;
    int line_num = 0;

    std::string current_namespace;
    size_t current_cls_idx = static_cast<size_t>(-1);
    bool in_fields = false;
    bool in_block_comment = false;
    bool pending_method = false;
    uint64_t pending_rva = 0;
    uint64_t pending_off = 0;

    size_t next_progress_byte = total_len / 20;

    while (pos < total_len) {
        size_t nl = content.find('\n', pos);
        if (nl == std::string::npos) nl = total_len;
        std::string_view raw_line(data + pos, nl - pos);
        pos = (nl < total_len) ? (nl + 1) : total_len;
        ++line_num;

        if (progress_cb && pos >= next_progress_byte) {
            float frac = 0.10f + 0.85f * (static_cast<float>(pos) / static_cast<float>(total_len));
            progress_cb(frac, "Parsing dump.cs (" + std::to_string(m_classes.size()) + " types)...");
            next_progress_byte += std::max<size_t>(total_len / 20, 1);
        }

        std::string_view s = trim_view(raw_line);
        if (s.empty()) continue;

        // Track multi-line /* ... */ comments
        if (in_block_comment) {
            if (s.find("*/") != std::string_view::npos) {
                in_block_comment = false;
            }
            continue;
        }
        if (s.starts_with("/*")) {
            if (s.find("*/") == std::string_view::npos) {
                in_block_comment = true;
            }
            continue;
        }

        // Track // Namespace: ...
        if (s.starts_with("// Namespace:")) {
            std::string_view ns = trim_view(s.substr(13));
            if (ns == "-") current_namespace.clear();
            else current_namespace = std::string(ns);
            continue;
        }

        // Check closing brace of active type (never let fields bleed across types)
        if (current_cls_idx != static_cast<size_t>(-1) && (s == "}" || s == "};")) {
            current_cls_idx = static_cast<size_t>(-1);
            in_fields = false;
            pending_method = false;
            continue;
        }

        // Check for a new type definition (class, struct, interface, enum)
        // Checking outside comments/attributes ensures enums & interfaces strictly close any prior class.
        if (s.find("class ") != std::string_view::npos ||
            s.find("struct ") != std::string_view::npos ||
            s.find("interface ") != std::string_view::npos ||
            s.find("enum ") != std::string_view::npos) {
            TypeHeaderParse hdr = parse_type_header(s);
            if (hdr.valid) {
                ParsedClass cls;
                cls.id = m_classes.size();
                cls.name = std::move(hdr.name);
                cls.short_name = std::move(hdr.short_name);
                cls.namespace_name = current_namespace;
                cls.full_name = current_namespace.empty()
                                    ? cls.name
                                    : (current_namespace + "." + cls.name);
                cls.kind = std::move(hdr.kind);
                cls.base_class = std::move(hdr.base_class);
                cls.type_def_index = hdr.type_def_index;
                cls.start_line = line_num;

                current_cls_idx = cls.id;
                in_fields = false;
                pending_method = false;

                if (cls.type_def_index >= 0) {
                    m_by_typedef_index[cls.type_def_index] = cls.id;
                }
                m_by_name[cls.name].push_back(cls.id);
                if (cls.full_name != cls.name) {
                    m_by_name[cls.full_name].push_back(cls.id);
                }
                if (cls.short_name != cls.name && cls.short_name != cls.full_name) {
                    m_by_name[cls.short_name].push_back(cls.id);
                }

                m_classes.push_back(std::move(cls));
                continue;
            }
        }

        if (current_cls_idx == static_cast<size_t>(-1)) continue;

        if (s == "// Fields") {
            in_fields = true;
            pending_method = false;
            continue;
        }
        if (s == "// Properties" || s == "// Methods") {
            in_fields = false;
            pending_method = false;
            continue;
        }
        if (s.starts_with("// RVA:")) {
            in_fields = false;
            pending_method = false;
            auto slice_hex = [](std::string_view sv) -> std::optional<uint64_t> {
                size_t end = 0;
                while (end < sv.size() && sv[end] != ' ' && sv[end] != '\t' && sv[end] != '\r') {
                    ++end;
                }
                return parse_hex_offset(sv.substr(0, end));
            };
            auto rva_pos = s.find("RVA: 0x");
            auto off_pos = s.find("Offset: 0x");
            if (rva_pos != std::string_view::npos) {
                auto rva_v = slice_hex(s.substr(rva_pos + 5));
                uint64_t off_v = 0;
                if (off_pos != std::string_view::npos) {
                    if (auto parsed_off = slice_hex(s.substr(off_pos + 8))) {
                        off_v = *parsed_off;
                    }
                }
                if (rva_v.has_value() && *rva_v > 0) {
                    pending_rva = *rva_v;
                    pending_off = (off_v > 0) ? off_v : *rva_v;
                    pending_method = true;
                }
            }
            continue;
        }

        if (pending_method) {
            pending_method = false;
            ParsedClass& cls = m_classes[current_cls_idx];
            if (cls.static_methods.size() < 32 &&
                (s.find(" static ") != std::string_view::npos || s.find(".cctor") != std::string_view::npos)) {
                cls.static_methods.push_back({pending_rva, pending_off, std::string(s), true});
            }
            continue;
        }

        if (in_fields) {
            ParsedField field;
            if (parse_field_line(s, line_num, field)) {
                ParsedClass& cls = m_classes[current_cls_idx];
                cls.field_index_by_name.try_emplace(field.name, cls.fields.size());
                cls.fields.push_back(std::move(field));
                ++m_total_fields;
            }
        }
    }

    if (progress_cb) {
        progress_cb(1.0f, "Parsed " + std::to_string(m_classes.size()) + " types, " +
                           std::to_string(m_total_fields) + " fields.");
    }
    return !m_classes.empty();
}

const ParsedClass* DumpCsParser::find_class(const std::string& class_name) const {
    if (class_name.empty()) return nullptr;
    auto it = m_by_name.find(class_name);
    if (it == m_by_name.end() || it->second.empty()) return nullptr;

    // 1. Prefer exact name match + non-enum/interface if multiple classes share short name
    const ParsedClass* fallback = nullptr;
    for (size_t id : it->second) {
        const ParsedClass& c = m_classes[id];
        if (c.name == class_name || c.full_name == class_name) {
            if (c.kind == "class" || c.kind == "struct") return &c;
            if (!fallback) fallback = &c;
        }
    }
    if (fallback) return fallback;

    // 2. Short name fallback
    for (size_t id : it->second) {
        const ParsedClass& c = m_classes[id];
        if (c.kind == "class" || c.kind == "struct") return &c;
    }
    return &m_classes[it->second.front()];
}

const ParsedClass* DumpCsParser::find_class_by_typedef(int type_def_index) const {
    auto it = m_by_typedef_index.find(type_def_index);
    if (it == m_by_typedef_index.end()) return nullptr;
    return &m_classes[it->second];
}

std::vector<const ParsedClass*> DumpCsParser::find_classes_by_name(const std::string& name) const {
    std::vector<const ParsedClass*> out;
    auto it = m_by_name.find(name);
    if (it == m_by_name.end()) return out;
    out.reserve(it->second.size());
    for (size_t id : it->second) {
        out.push_back(&m_classes[id]);
    }
    return out;
}

const ParsedClass* DumpCsParser::resolve_base_class(const ParsedClass& cls) const {
    if (cls.base_class.empty()) return nullptr;
    // If nested class e.g. "PlayerNetwork.Foo" extends "Bar", try "PlayerNetwork.Bar" first
    auto dot = cls.name.rfind('.');
    if (dot != std::string::npos && cls.base_class.find('.') == std::string::npos) {
        std::string sibling = cls.name.substr(0, dot + 1) + cls.base_class;
        if (const ParsedClass* p = find_class(sibling)) return p;
    }
    if (!cls.namespace_name.empty() && cls.base_class.find('.') == std::string::npos) {
        std::string ns_qualified = cls.namespace_name + "." + cls.base_class;
        if (const ParsedClass* p = find_class(ns_qualified)) return p;
    }
    return find_class(cls.base_class);
}

std::optional<std::string> DumpCsParser::find_field_offset(
    const std::string& class_name,
    const std::string& field_name,
    bool walk_inheritance,
    std::string* out_found_class
) const {
    const ParsedClass* cls = find_class(class_name);
    if (!cls || field_name.empty()) return std::nullopt;

    std::vector<bool> visited(m_classes.size(), false);
    while (cls && !visited[cls->id]) {
        visited[cls->id] = true;
        auto fit = cls->field_index_by_name.find(field_name);
        if (fit != cls->field_index_by_name.end()) {
            if (out_found_class) *out_found_class = cls->name;
            return cls->fields[fit->second].offset_hex;
        }
        if (!walk_inheritance) break;
        cls = resolve_base_class(*cls);
    }
    return std::nullopt;
}

std::optional<std::pair<std::string, ParsedField>> DumpCsParser::find_obfuscated_field(
    const std::string& obf_name
) const {
    if (obf_name.empty()) return std::nullopt;
    for (const auto& cls : m_classes) {
        auto it = cls.field_index_by_name.find(obf_name);
        if (it != cls.field_index_by_name.end()) {
            return std::make_pair(cls.name, cls.fields[it->second]);
        }
    }
    return std::nullopt;
}

void DumpCsParser::build_ordered_fields_recursive(
    size_t class_id,
    std::vector<bool>& visited,
    std::vector<OrderedField>& out
) const {
    if (class_id >= m_classes.size() || visited[class_id]) return;
    visited[class_id] = true;

    const ParsedClass& cls = m_classes[class_id];
    if (const ParsedClass* base = resolve_base_class(cls)) {
        build_ordered_fields_recursive(base->id, visited, out);
    }

    for (const auto& f : cls.fields) {
        // Static and const fields live outside instance memory layout
        if (f.is_static || f.is_const) continue;
        OrderedField of;
        of.offset = f.offset;
        of.name = f.name;
        of.type = f.type;
        of.normalized_type = f.normalized_type;
        of.offset_hex = f.offset_hex;
        of.declared_in = cls.name;
        of.is_obfuscated = f.is_obfuscated;
        of.is_backing = f.is_backing;
        out.push_back(std::move(of));
    }
}

const std::vector<OrderedField>& DumpCsParser::resolve_ordered_fields_by_id(size_t class_id) const {
    if (class_id >= m_classes.size()) return s_empty_ordered;
    auto cached = m_ordered_cache.find(class_id);
    if (cached != m_ordered_cache.end()) return cached->second;

    std::vector<OrderedField> ordered;
    std::vector<bool> visited(m_classes.size(), false);
    build_ordered_fields_recursive(class_id, visited, ordered);

    // stable_sort preserves declaration/inheritance order when two fields share an offset
    std::stable_sort(ordered.begin(), ordered.end(), [](const OrderedField& a, const OrderedField& b) {
        return a.offset < b.offset;
    });

    auto [it, _] = m_ordered_cache.emplace(class_id, std::move(ordered));
    return it->second;
}

const std::vector<OrderedField>& DumpCsParser::resolve_ordered_fields(const std::string& class_name) const {
    const ParsedClass* cls = find_class(class_name);
    if (!cls) return s_empty_ordered;
    return resolve_ordered_fields_by_id(cls->id);
}

std::vector<OrderedField> DumpCsParser::get_fields_near_offset(
    const std::string& class_name,
    uint32_t target_offset,
    uint32_t radius
) const {
    std::vector<OrderedField> out;
    const auto& ordered = resolve_ordered_fields(class_name);
    for (const auto& f : ordered) {
        uint32_t diff = (f.offset >= target_offset) ? (f.offset - target_offset) : (target_offset - f.offset);
        if (diff <= radius) {
            out.push_back(f);
        }
    }
    return out;
}

// ============================================================================
//  ScriptJsonParser (SAX streaming via nlohmann::json)
// ============================================================================

namespace {

class ScriptMetadataSax : public nlohmann::json::json_sax_t {
public:
    explicit ScriptMetadataSax(std::vector<ScriptMetadataEntry>& out)
        : m_out(out) {}

    bool null() override { return true; }
    bool boolean(bool) override { return true; }

    bool number_integer(number_integer_t val) override {
        if (m_in_item && m_current_key == "Address" && val >= 0) {
            m_current.address = static_cast<uint64_t>(val);
        }
        return true;
    }

    bool number_unsigned(number_unsigned_t val) override {
        if (m_in_item && m_current_key == "Address") {
            m_current.address = static_cast<uint64_t>(val);
        }
        return true;
    }

    bool number_float(number_float_t, const string_t&) override { return true; }

    bool string(string_t& val) override {
        if (m_in_item) {
            if (m_current_key == "Name") m_current.name = std::move(val);
            else if (m_current_key == "Signature") m_current.signature = std::move(val);
        }
        return true;
    }

    bool binary(binary_t&) override { return true; }

    bool start_object(std::size_t) override {
        ++m_obj_depth;
        if (m_in_metadata_array && m_obj_depth == 2) {
            m_in_item = true;
            m_current = ScriptMetadataEntry{};
            m_current_key.clear();
        }
        return true;
    }

    bool end_object() override {
        if (m_in_item && m_obj_depth == 2) {
            m_out.push_back(std::move(m_current));
            m_in_item = false;
        }
        --m_obj_depth;
        return true;
    }

    bool start_array(std::size_t) override {
        ++m_arr_depth;
        if (m_obj_depth == 1 && m_arr_depth == 1 && m_top_key == "ScriptMetadata") {
            m_in_metadata_array = true;
        }
        return true;
    }

    bool end_array() override {
        if (m_in_metadata_array && m_arr_depth == 1) {
            m_in_metadata_array = false;
        }
        --m_arr_depth;
        return true;
    }

    bool key(string_t& val) override {
        if (m_obj_depth == 1 && m_arr_depth == 0) {
            m_top_key = val;
        } else if (m_in_item && m_obj_depth == 2) {
            m_current_key = val;
        }
        return true;
    }

    bool parse_error(std::size_t, const std::string&, const nlohmann::json::exception& ex) override {
        m_error = ex.what();
        return false;
    }

    const std::string& error() const { return m_error; }

private:
    std::vector<ScriptMetadataEntry>& m_out;
    int m_obj_depth = 0;
    int m_arr_depth = 0;
    bool m_in_metadata_array = false;
    bool m_in_item = false;
    std::string m_top_key;
    std::string m_current_key;
    ScriptMetadataEntry m_current;
    std::string m_error;
};

} // namespace

ScriptJsonResult ScriptJsonParser::parse(
    const std::string& script_json_path,
    const std::string& init_base_symbol,
    UpdaterProgressCallback progress_cb
) {
    ScriptJsonResult res;
    res.path = script_json_path;
    res.init_base_symbol = init_base_symbol;

    if (progress_cb) progress_cb(0.05f, "Reading script.json metadata...");

    std::ifstream file(to_fs_path(script_json_path), std::ios::binary);
    if (!file.is_open()) {
        res.error = "Failed to open script.json: " + script_json_path;
        return res;
    }

    ScriptMetadataSax sax(res.metadata);
    bool ok = json::sax_parse(file, &sax);
    if (!ok) {
        res.error = sax.error().empty() ? "Invalid script.json format" : sax.error();
        return res;
    }

    res.loaded = true;
    res.metadata_count = res.metadata.size();

    // 1. Exact match on configured InitBase symbol (default: COW.GameFacade_TypeInfo)
    for (const auto& entry : res.metadata) {
        if (entry.name == init_base_symbol && entry.address != 0) {
            res.init_base_address = entry.address;
            res.init_base_symbol = entry.name;
            break;
        }
    }

    // 2. Fallback match if exact symbol wasn't found
    if (!res.init_base_address.has_value()) {
        for (const auto& entry : res.metadata) {
            if (entry.address == 0) continue;
            if (entry.name == "GameFacade_TypeInfo" ||
                entry.name.ends_with(".GameFacade_TypeInfo") ||
                entry.signature == "COW_GameFacade_c*" ||
                entry.signature == "GameFacade_c*") {
                res.init_base_address = entry.address;
                res.init_base_symbol = entry.name;
                break;
            }
        }
    }

    if (progress_cb) {
        progress_cb(1.0f, "Parsed script.json (" + std::to_string(res.metadata_count) + " metadata entries).");
    }
    return res;
}

std::optional<ScriptMetadataEntry> ScriptJsonParser::find_entry(
    const ScriptJsonResult& data,
    const std::string& exact_name
) {
    for (const auto& entry : data.metadata) {
        if (entry.name == exact_name) return entry;
    }
    return std::nullopt;
}

std::vector<ScriptMetadataEntry> ScriptJsonParser::search_entries(
    const ScriptJsonResult& data,
    const std::string& query,
    size_t max_results
) {
    std::vector<ScriptMetadataEntry> out;
    std::string lq = to_lower_str(query);
    for (const auto& entry : data.metadata) {
        if (lq.empty() ||
            to_lower_str(entry.name).find(lq) != std::string::npos ||
            to_lower_str(entry.signature).find(lq) != std::string::npos) {
            out.push_back(entry);
            if (out.size() >= max_results) break;
        }
    }
    return out;
}

// ============================================================================
//  FingerprintLearner
// ============================================================================

std::unordered_map<std::string, Fingerprint> FingerprintLearner::learn(
    const std::string& old_dump_path,
    const std::vector<MappingEntry>& mappings,
    UpdaterProgressCallback progress_cb
) {
    DumpCsParser parser;
    if (!parser.parse(old_dump_path, [&](float frac, const std::string& msg) {
        if (progress_cb) progress_cb(frac * 0.75f, msg);
    })) {
        return {};
    }
    if (progress_cb) progress_cb(0.80f, "Learning structural fingerprints...");
    auto fps = learn_from_parser(parser, mappings);
    if (progress_cb) progress_cb(1.0f, "Learned " + std::to_string(fps.size()) + " fingerprints.");
    return fps;
}

std::unordered_map<std::string, Fingerprint> FingerprintLearner::learn_from_parser(
    const DumpCsParser& parser,
    const std::vector<MappingEntry>& mappings
) {
    std::unordered_map<std::string, Fingerprint> fps;
    for (const auto& m : mappings) {
        if (m.type == "const" || m.target_class.empty()) continue;
        if (auto fp = learn_one(parser, m)) {
            fps[fp->field_key] = std::move(*fp);
        }
    }
    return fps;
}

std::optional<Fingerprint> FingerprintLearner::learn_one(
    const DumpCsParser& parser,
    const MappingEntry& entry
) {
    const ParsedClass* owner_cls = parser.find_class(entry.target_class);
    if (!owner_cls) return std::nullopt;

    const auto& ordered = parser.resolve_ordered_fields_by_id(owner_cls->id);
    if (ordered.empty()) return std::nullopt;

    auto target_off_opt = parse_hex_offset(entry.offset);
    if (!target_off_opt.has_value()) return std::nullopt;
    uint32_t target_off = static_cast<uint32_t>(*target_off_opt);

    // Locate target index: if multiple fields share an offset, prefer matching obf/name
    size_t idx = ordered.size();
    for (size_t k = 0; k < ordered.size(); ++k) {
        if (ordered[k].offset == target_off) {
            if (!entry.obf.empty() && ordered[k].name == entry.obf) {
                idx = k;
                break;
            }
            if (!entry.real_field.empty() && ordered[k].name == entry.real_field) {
                idx = k;
                break;
            }
            if (ordered[k].name == entry.field_name) {
                idx = k;
                break;
            }
            if (idx == ordered.size()) idx = k;
        }
    }
    if (idx >= ordered.size()) return std::nullopt;

    const OrderedField& target = ordered[idx];

    Fingerprint fp;
    fp.field_key = entry.category + "::" + entry.field_name;
    fp.owner_class = entry.target_class;
    fp.owner_kind = owner_cls->kind;
    fp.target_offset = target_off;
    fp.field_type = target.type;
    fp.normalized_field_type = target.normalized_type;
    fp.known_name = target.is_obfuscated ? "" : target.name;
    fp.learned_ptr_size = parser.pointer_size();
    fp.relative_pos = static_cast<double>(idx) / static_cast<double>(std::max<size_t>(1, ordered.size()));

    size_t lo = (idx > static_cast<size_t>(Fingerprint::WINDOW)) ? (idx - Fingerprint::WINDOW) : 0;
    size_t hi = std::min(ordered.size(), idx + static_cast<size_t>(Fingerprint::WINDOW) + 1);
    for (size_t k = lo; k < hi; ++k) {
        fp.neighbor_types.push_back(ordered[k].type);
    }

    // Find nearest stable-named anchor, falling back to nearest distinct stable-typed field,
    // then any stable-typed field (never self-anchoring inside a same-type run if avoidable).
    uint32_t best_dist = UINT32_MAX;
    size_t best_anchor = ordered.size();
    for (size_t k = 0; k < ordered.size(); ++k) {
        if (k == idx) continue;
        if (!ordered[k].is_obfuscated) {
            uint32_t d = (ordered[k].offset >= target_off)
                             ? (ordered[k].offset - target_off)
                             : (target_off - ordered[k].offset);
            if (d < best_dist) {
                best_dist = d;
                best_anchor = k;
            }
        }
    }
    if (best_anchor == ordered.size()) {
        for (size_t k = 0; k < ordered.size(); ++k) {
            if (k == idx) continue;
            if (is_stable_type(ordered[k].type) && ordered[k].normalized_type != target.normalized_type) {
                uint32_t d = (ordered[k].offset >= target_off)
                                 ? (ordered[k].offset - target_off)
                                 : (target_off - ordered[k].offset);
                if (d < best_dist) {
                    best_dist = d;
                    best_anchor = k;
                }
            }
        }
    }
    if (best_anchor == ordered.size()) {
        for (size_t k = 0; k < ordered.size(); ++k) {
            if (k == idx) continue;
            if (is_stable_type(ordered[k].type)) {
                uint32_t d = (ordered[k].offset >= target_off)
                                 ? (ordered[k].offset - target_off)
                                 : (target_off - ordered[k].offset);
                if (d < best_dist) {
                    best_dist = d;
                    best_anchor = k;
                }
            }
        }
    }
    if (best_anchor < ordered.size()) {
        fp.has_anchor = true;
        fp.anchor_name = ordered[best_anchor].name;
        fp.anchor_type = ordered[best_anchor].type;
        fp.anchor_delta = static_cast<int64_t>(target_off) - static_cast<int64_t>(ordered[best_anchor].offset);
        fp.anchor_idx_delta = static_cast<int>(idx) - static_cast<int>(best_anchor);
    }

    // Detect contiguous run of same normalized type
    if (!target.normalized_type.empty()) {
        size_t rstart = idx;
        while (rstart > 0 && ordered[rstart - 1].normalized_type == target.normalized_type) {
            --rstart;
        }
        size_t rend = idx;
        while (rend + 1 < ordered.size() && ordered[rend + 1].normalized_type == target.normalized_type) {
            ++rend;
        }
        int rlen = static_cast<int>(rend - rstart + 1);
        if (rlen >= 2) {
            fp.run_type = target.type;
            fp.run_ordinal = static_cast<int>(idx - rstart);
            fp.run_len = rlen;
        }
    }

    // Owner class layout signature when owner name (or nested segment) is obfuscated
    fp.owner_is_obf = is_obfuscated_name(entry.target_class);
    fp.owner_field_count = ordered.size();
    if (fp.owner_is_obf) {
        fp.owner_sig.reserve(ordered.size());
        for (const auto& f : ordered) {
            fp.owner_sig.push_back({f.offset, f.type, f.normalized_type});
        }
    }

    return fp;
}

// ============================================================================
//  FingerprintMatcher
// ============================================================================

bool FingerprintMatcher::parse_new(const std::string& new_dump_path, UpdaterProgressCallback progress_cb) {
    m_external_parser = nullptr;
    m_owner_cache.clear();
    return m_owned_parser.parse(new_dump_path, progress_cb);
}

void FingerprintMatcher::set_parser(const DumpCsParser* external_parser) {
    m_external_parser = external_parser;
    m_owner_cache.clear();
}

const DumpCsParser& FingerprintMatcher::parser() const {
    return m_external_parser ? *m_external_parser : m_owned_parser;
}

std::pair<std::string, double> FingerprintMatcher::resolve_owner(const Fingerprint& fp) {
    const DumpCsParser& p = parser();

    if (const ParsedClass* direct = p.find_class(fp.owner_class)) {
        return {direct->name, 1.0};
    }

    if (!fp.owner_is_obf || fp.owner_sig.empty()) {
        return {"", 0.0};
    }

    auto cached = m_owner_cache.find(fp.owner_class);
    if (cached != m_owner_cache.end()) {
        return cached->second;
    }

    // If nested class with a readable parent (e.g. "PlayerNetwork.HHCBNAPCKHF"),
    // prefer candidates sharing that readable parent prefix.
    std::string required_prefix;
    auto dot = fp.owner_class.rfind('.');
    if (dot != std::string::npos) {
        std::string parent = fp.owner_class.substr(0, dot);
        if (!is_obfuscated_name(parent)) {
            required_prefix = parent + ".";
        }
    }

    std::vector<std::string> want_norm;
    want_norm.reserve(fp.owner_sig.size());
    std::vector<std::string> want_stable;
    for (const auto& e : fp.owner_sig) {
        want_norm.push_back(e.normalized_type.empty() ? normalize_type(e.type) : e.normalized_type);
        if (is_stable_type(e.type)) {
            want_stable.push_back(e.type);
        }
    }
    std::sort(want_stable.begin(), want_stable.end());
    want_stable.erase(std::unique(want_stable.begin(), want_stable.end()), want_stable.end());

    const bool cross_arch = (fp.learned_ptr_size > 0 && fp.learned_ptr_size != p.pointer_size());
    const int margin = std::max(10, static_cast<int>(fp.owner_field_count * 3 / 5));
    std::string best_name;
    double best_score = 0.0;

    for (const auto& cls : p.classes()) {
        if (cls.kind != fp.owner_kind && !(cls.kind == "class" && fp.owner_kind == "class")) {
            continue;
        }
        if (!required_prefix.empty() && !cls.name.starts_with(required_prefix)) {
            continue;
        }
        // Quick upper-bound check before resolving inheritance (inheritance only adds fields)
        if (static_cast<int>(cls.fields.size()) > static_cast<int>(fp.owner_field_count) + margin + 8) {
            continue;
        }

        const auto& ordered = p.resolve_ordered_fields_by_id(cls.id);
        if (ordered.empty()) continue;

        int diff = static_cast<int>(ordered.size()) - static_cast<int>(fp.owner_field_count);
        if (std::abs(diff) > margin) continue;

        // Fast stable-type intersection gate before expensive LCS
        if (want_stable.size() >= 2) {
            size_t overlap = 0;
            for (const auto& wt : want_stable) {
                for (const auto& cf : ordered) {
                    if (cf.type == wt) {
                        ++overlap;
                        break;
                    }
                }
            }
            if (overlap == 0) continue;
        }

        std::vector<std::string> cand_norm;
        cand_norm.reserve(ordered.size());
        std::unordered_map<uint32_t, size_t> cand_by_off;
        cand_by_off.reserve(ordered.size());
        for (size_t i = 0; i < ordered.size(); ++i) {
            cand_norm.push_back(ordered[i].normalized_type);
            cand_by_off.try_emplace(ordered[i].offset, i);
        }

        double lcs = lcs_ratio(want_norm, cand_norm);

        double aligned_sum = 0.0;
        for (size_t si = 0; si < fp.owner_sig.size(); ++si) {
            const auto& se = fp.owner_sig[si];
            std::string sn = se.normalized_type.empty() ? normalize_type(se.type) : se.normalized_type;
            auto cit = cand_by_off.find(se.offset);
            if (cit == cand_by_off.end() && cross_arch && fp.learned_ptr_size > 0) {
                uint32_t scaled_off = static_cast<uint32_t>(
                    (static_cast<uint64_t>(se.offset) * static_cast<uint64_t>(p.pointer_size())) /
                    static_cast<uint64_t>(fp.learned_ptr_size));
                cit = cand_by_off.find(scaled_off);
            }
            if (cit != cand_by_off.end()) {
                const auto& cf = ordered[cit->second];
                if (cf.type == se.type) {
                    aligned_sum += 1.0;
                } else if (cf.normalized_type == sn) {
                    aligned_sum += 0.85;
                }
            } else if (cross_arch && !ordered.empty()) {
                // Relative-index fallback when pointer sizes differ
                size_t approx_idx = (si * ordered.size()) / std::max<size_t>(1, fp.owner_sig.size());
                if (approx_idx < ordered.size()) {
                    const auto& cf = ordered[approx_idx];
                    if (cf.type == se.type) aligned_sum += 0.75;
                    else if (cf.normalized_type == sn) aligned_sum += 0.60;
                }
            }
        }
        double aligned_ratio = aligned_sum / static_cast<double>(std::max<size_t>(1, fp.owner_sig.size()));
        double score = cross_arch
                           ? (0.72 * lcs + 0.28 * aligned_ratio)
                           : (0.55 * lcs + 0.45 * aligned_ratio);
        if (!required_prefix.empty()) {
            score = std::min(1.0, score + 0.05);
        }

        if (score > best_score) {
            best_score = score;
            best_name = cls.name;
        }
    }

    if (best_score < 0.50) {
        best_name.clear();
    }

    std::pair<std::string, double> result{best_name, best_score};
    m_owner_cache[fp.owner_class] = result;
    return result;
}

std::pair<double, std::string> FingerprintMatcher::score_candidate(
    const Fingerprint& fp,
    const std::vector<OrderedField>& ordered,
    size_t idx,
    double* out_type_score
) const {
    const OrderedField& cand = ordered[idx];
    std::vector<std::string> why;
    const bool cross_arch = (fp.learned_ptr_size > 0 && fp.learned_ptr_size != parser().pointer_size());

    // 1. Type match [0..1] or stable mismatch penalty
    double type_score = 0.0;
    double type_penalty = 0.0;
    std::string fp_norm = fp.normalized_field_type.empty()
                              ? normalize_type(fp.field_type)
                              : fp.normalized_field_type;

    if (!fp.field_type.empty()) {
        std::string resolved_fp_type;
        auto oc_it = m_owner_cache.find(fp.field_type);
        if (oc_it != m_owner_cache.end() && !oc_it->second.first.empty()) {
            resolved_fp_type = oc_it->second.first;
        }
        if (cand.type == fp.field_type || (!resolved_fp_type.empty() && cand.type == resolved_fp_type)) {
            type_score = 1.0;
            why.push_back("type");
        } else if (cand.normalized_type == fp_norm) {
            type_score = (fp_norm.find("<OBF>") != std::string::npos) ? 0.92 : 1.0;
            why.push_back("type~");
        } else if (type_matches_flexible(cand.type, fp.field_type)) {
            type_score = 0.80;
            why.push_back("alias");
        } else if (is_stable_type(fp.field_type)) {
            type_penalty = 0.35;
        }
    }
    if (out_type_score) *out_type_score = type_score;

    // 2. Normalized neighbor LCS [0..1]
    double nbr_score = 0.0;
    if (!fp.neighbor_types.empty()) {
        std::vector<std::string> want_nbr;
        want_nbr.reserve(fp.neighbor_types.size());
        for (const auto& t : fp.neighbor_types) {
            want_nbr.push_back(normalize_type(t));
        }

        size_t lo = (idx > static_cast<size_t>(Fingerprint::WINDOW)) ? (idx - Fingerprint::WINDOW) : 0;
        size_t hi = std::min(ordered.size(), idx + static_cast<size_t>(Fingerprint::WINDOW) + 1);
        std::vector<std::string> cand_nbr;
        cand_nbr.reserve(hi - lo);
        for (size_t j = lo; j < hi; ++j) {
            cand_nbr.push_back(ordered[j].normalized_type);
        }

        nbr_score = lcs_ratio(want_nbr, cand_nbr);
        if (nbr_score > 0.50) {
            std::ostringstream ss;
            ss << "nbr" << std::fixed << std::setprecision(2) << nbr_score;
            why.push_back(ss.str());
        }
    }

    // 3. Anchor delta [0..1] (supports both byte delta and field-ordinal delta)
    double anchor_score = 0.0;
    if (fp.has_anchor && (!fp.anchor_name.empty() || !fp.anchor_type.empty())) {
        std::optional<size_t> anchor_idx;
        if (!fp.anchor_name.empty()) {
            for (size_t k = 0; k < ordered.size(); ++k) {
                if (ordered[k].name == fp.anchor_name) {
                    anchor_idx = k;
                    break;
                }
            }
        }
        if (!anchor_idx.has_value() && !fp.anchor_type.empty()) {
            std::string anchor_norm = normalize_type(fp.anchor_type);
            int64_t best_metric = INT64_MAX;
            for (size_t k = 0; k < ordered.size(); ++k) {
                if (k == idx) continue;
                const auto& o = ordered[k];
                if (o.type == fp.anchor_type || o.normalized_type == anchor_norm) {
                    int actual_idx_delta = static_cast<int>(idx) - static_cast<int>(k);
                    int idx_diff = std::abs(actual_idx_delta - fp.anchor_idx_delta);
                    int64_t delta = static_cast<int64_t>(cand.offset) - static_cast<int64_t>(o.offset);
                    int64_t byte_diff = std::abs(delta - fp.anchor_delta);
                    int64_t metric = (fp.anchor_idx_delta != 0)
                                         ? (static_cast<int64_t>(idx_diff) * 1000 + byte_diff)
                                         : byte_diff;
                    if (metric < best_metric) {
                        best_metric = metric;
                        anchor_idx = k;
                    }
                }
            }
        }
        if (anchor_idx.has_value()) {
            const auto& anch = ordered[*anchor_idx];
            int64_t actual_delta = static_cast<int64_t>(cand.offset) - static_cast<int64_t>(anch.offset);
            int64_t byte_diff = std::abs(actual_delta - fp.anchor_delta);
            if (byte_diff == 0) {
                anchor_score = 1.0;
                why.push_back("anchor=");
            } else if (byte_diff <= 8) {
                anchor_score = 0.50;
                why.push_back("anchor~");
            } else if (byte_diff <= 16) {
                anchor_score = 0.25;
                why.push_back("anchor~");
            }

            if (fp.anchor_idx_delta != 0) {
                int actual_idx_delta = static_cast<int>(idx) - static_cast<int>(*anchor_idx);
                int idx_diff = std::abs(actual_idx_delta - fp.anchor_idx_delta);
                double idx_anchor_sc = 0.0;
                if (idx_diff == 0) idx_anchor_sc = 0.95;
                else if (idx_diff == 1) idx_anchor_sc = 0.70;
                else if (idx_diff == 2) idx_anchor_sc = 0.40;
                if (idx_anchor_sc > anchor_score) {
                    anchor_score = idx_anchor_sc;
                    if (idx_diff == 0) why.push_back("aidx=");
                    else why.push_back("aidx~");
                }
            }
        }
    }

    // 4. Same-type run ordinal & length [0..1] (only when learned field belongs to a run >= 2)
    double run_score = 0.0;
    const bool has_run = (fp.run_len >= 2 && !fp.run_type.empty());
    bool cand_in_run = false;
    if (has_run) {
        std::string run_norm = normalize_type(fp.run_type);
        if (cand.normalized_type == run_norm) {
            size_t rstart = idx;
            while (rstart > 0 && ordered[rstart - 1].normalized_type == run_norm) {
                --rstart;
            }
            size_t rend = idx;
            while (rend + 1 < ordered.size() && ordered[rend + 1].normalized_type == run_norm) {
                ++rend;
            }
            int run_len = static_cast<int>(rend - rstart + 1);
            int ordinal = static_cast<int>(idx - rstart);
            if (run_len >= 2) {
                cand_in_run = true;
                if (ordinal == fp.run_ordinal) {
                    run_score += 0.70;
                    why.push_back("run=");
                } else if (std::abs(ordinal - fp.run_ordinal) <= 1) {
                    run_score += 0.35;
                    why.push_back("run~");
                }
                if (std::abs(run_len - fp.run_len) <= 2) {
                    run_score += 0.30;
                    why.push_back("runlen");
                }
            }
        }
    }

    // 5. Offset proximity prior [0..1]
    double prox_score = 0.0;
    if (cross_arch && !ordered.empty()) {
        double cand_rel = static_cast<double>(idx) / static_cast<double>(ordered.size());
        double rel_diff = std::abs(cand_rel - fp.relative_pos);
        prox_score = std::max(0.0, 1.0 - rel_diff * 5.0);
    } else {
        uint32_t off_dist = (cand.offset >= fp.target_offset)
                                ? (cand.offset - fp.target_offset)
                                : (fp.target_offset - cand.offset);
        if (off_dist <= 0x20) {
            prox_score = 1.0;
        } else if (off_dist < 0x120) {
            prox_score = 1.0 - static_cast<double>(off_dist - 0x20) / static_cast<double>(0x120 - 0x20);
        }
    }

    // If a run broke across builds (e.g. a field was inserted between 2 Quaternions)
    // but type + exact anchor matched cleanly, don't let missing run penalize the score.
    const bool use_run_weight = has_run && (cand_in_run || anchor_score < 0.90);

    // Normalize weights cleanly across active structural signals
    double w_type = use_run_weight ? 0.22 : 0.26;
    double w_nbr  = use_run_weight ? 0.26 : 0.32;
    double w_anc  = fp.has_anchor ? (use_run_weight ? 0.22 : 0.28) : 0.0;
    double w_run  = use_run_weight ? 0.18 : 0.0;
    double w_prox = use_run_weight ? 0.12 : 0.14;

    double active_sum = w_type + w_nbr + w_anc + w_run + w_prox;
    if (active_sum > 0.0 && std::abs(active_sum - 1.0) > 1e-6) {
        w_type /= active_sum;
        w_nbr  /= active_sum;
        w_anc  /= active_sum;
        w_run  /= active_sum;
        w_prox /= active_sum;
    }

    double base_score = w_type * type_score + w_nbr * nbr_score + w_anc * anchor_score + w_run * run_score;
    double total = base_score - type_penalty;
    if (total > 0.0) {
        total += w_prox * prox_score;
        if (prox_score > 0.50) {
            why.push_back("near");
        }
    }

    total = std::clamp(total, 0.0, 0.98);

    std::string reason;
    for (size_t i = 0; i < why.size(); ++i) {
        if (i > 0) reason += ',';
        reason += why[i];
    }
    return {total, reason};
}

FingerprintMatchResult FingerprintMatcher::match_one(const Fingerprint& fp) {
    FingerprintMatchResult res;
    res.source = "FP";

    auto [owner, owner_score] = resolve_owner(fp);
    if (owner.empty()) {
        res.reason = "class " + fp.owner_class + " not found";
        return res;
    }
    res.resolved_owner = owner;
    res.owner_score = owner_score;

    const auto& ordered = parser().resolve_ordered_fields(owner);
    if (ordered.empty()) {
        res.reason = "class " + owner + " empty";
        return res;
    }

    std::string owner_note;
    if (owner != fp.owner_class) {
        std::ostringstream ss;
        ss << " [owner~" << owner << " " << std::fixed << std::setprecision(2) << owner_score << "]";
        owner_note = ss.str();
    }

    // 1. Exact surviving non-obfuscated name -> near-certain
    if (!fp.known_name.empty()) {
        for (const auto& f : ordered) {
            if (f.name == fp.known_name) {
                res.found = true;
                res.offset = f.offset;
                res.offset_hex = f.offset_hex;
                res.confidence = 0.99;
                res.reason = "name " + f.name + owner_note;
                return res;
            }
        }
    }

    // 2. Structural scoring across every field in the class
    struct Scored {
        double score;
        double type_score;
        size_t idx;
        std::string reason;
    };
    std::vector<Scored> scored;
    scored.reserve(ordered.size());

    double owner_factor = (owner_score >= 1.0) ? 1.0 : (0.90 + 0.10 * std::clamp(owner_score, 0.5, 1.0));

    for (size_t k = 0; k < ordered.size(); ++k) {
        double t_sc = 0.0;
        auto [sc, why] = score_candidate(fp, ordered, k, &t_sc);
        sc = std::min(0.98, sc * owner_factor);
        if (sc > 0.05) {
            scored.push_back({sc, t_sc, k, std::move(why)});
        }
    }

    if (scored.empty()) {
        res.reason = "no candidate" + owner_note;
        return res;
    }

    std::sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) {
        return a.score > b.score;
    });

    const size_t cand_count = std::min<size_t>(5, scored.size());
    for (size_t i = 0; i < cand_count; ++i) {
        const auto& s = scored[i];
        const auto& f = ordered[s.idx];
        FingerprintCandidate fc;
        fc.offset = f.offset;
        fc.offset_hex = f.offset_hex;
        fc.field_name = f.name;
        fc.field_type = f.type;
        fc.score = std::round(s.score * 1000.0) / 1000.0;
        fc.reason = s.reason;
        res.candidates.push_back(std::move(fc));
    }

    const auto& best = scored.front();
    const auto& best_f = ordered[best.idx];
    double final_conf = best.score;
    // Margin-based uniqueness calibration: if the type matched strongly and the top candidate
    // clearly separates from #2 in the same class, promote into HIGH confidence.
    if (best.type_score >= 0.85 && best.score >= 0.72) {
        double margin = (scored.size() == 1) ? 0.50 : (best.score - scored[1].score);
        if (margin >= 0.12) {
            final_conf = std::min(0.95, std::max(final_conf, best.score + 0.18));
        } else if (best.type_score >= 0.98 && best.score >= 0.85 &&
                   (best.reason.find("anchor=") != std::string::npos ||
                    best.reason.find("aidx=") != std::string::npos ||
                    best.reason.find("run=") != std::string::npos) &&
                   best.reason.find("near") != std::string::npos &&
                   margin >= 0.014) {
            // Exact type + anchor/run + proximity beating weaker runner
            final_conf = std::min(0.93, std::max(final_conf, best.score + 0.06));
        } else if (fp.run_len >= 2 && margin >= 0.02 &&
                   best.score >= 0.78 &&
                   best.reason.find("run=") != std::string::npos &&
                   (best.reason.find("anchor=") != std::string::npos ||
                    best.reason.find("aidx=") != std::string::npos ||
                    best.reason.find("nbr1.00") != std::string::npos ||
                    best.reason.find("nbr0.9") != std::string::npos)) {
            // Homogeneous run element matching its exact ordinal & anchor/strong neighbors
            final_conf = std::min(0.94, std::max(final_conf, best.score + 0.12));
        }
    }
    res.found = true;
    res.offset = best_f.offset;
    res.offset_hex = best_f.offset_hex;
    res.confidence = std::round(std::min(final_conf, 0.98) * 1000.0) / 1000.0;
    res.reason = best.reason + owner_note;
    return res;
}

std::unordered_map<std::string, FingerprintMatchResult> FingerprintMatcher::match_all(
    const std::unordered_map<std::string, Fingerprint>& fingerprints,
    UpdaterProgressCallback progress_cb
) {
    std::unordered_map<std::string, FingerprintMatchResult> out;
    size_t i = 0;
    const size_t n = fingerprints.size();
    for (const auto& [key, fp] : fingerprints) {
        out[key] = match_one(fp);
        ++i;
        if (progress_cb && (i % 8 == 0 || i == n)) {
            progress_cb(static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, n)),
                        "Matching fingerprints (" + std::to_string(i) + "/" + std::to_string(n) + ")...");
        }
    }
    return out;
}

// ============================================================================
//  OffsetUpdater
// ============================================================================

std::string OffsetResultRow::effective_offset(bool require_high_conf) const {
    if (user_overridden && !new_offset.empty() && parse_hex_offset(new_offset).has_value()) {
        return new_offset;
    }
    if (require_high_conf) {
        if (hybrid_status == HybridStatus::High && !new_offset.empty() && parse_hex_offset(new_offset).has_value()) {
            return new_offset;
        }
        return old_offset.empty() ? "0x0" : old_offset;
    }
    if (!new_offset.empty() && parse_hex_offset(new_offset).has_value()) {
        return new_offset;
    }
    return old_offset.empty() ? "0x0" : old_offset;
}

OffsetUpdater::OffsetUpdater() {
    reset_default_mappings();
}

void OffsetUpdater::reset_default_mappings() {
    m_mappings = default_mappings();
}

std::vector<MappingEntry> OffsetUpdater::default_mappings() {
    return {
        // ── BaseChain ──
        {"BaseChain", "InitBase",     "0xAEFCEC8", "", "const",      "", "InitBase", "IL2CPP base pointer constant", true},
        {"BaseChain", "StaticClass",  "0x5C",      "", "ptr",        "", "", "", true},
        {"BaseChain", "CurrentMatch", "0x50",      "m_Match",              "ptr",        "MatchGame", "", "", false},
        {"BaseChain", "LocalPlayer",  "0x94",      "FJPEHEGICBO",          "ptr",        "NFJPHMKKEBF", "", "", false},
        {"BaseChain", "DictEntities", "0x68",      "m_ReplicationEntitis", "Dictionary", "MatchGame", "", "", false},

        // ── PlayerState ──
        {"PlayerState", "IsDead",     "0x50",   "FHMPKFMFEPM",   "bool",   "AttackableEntity", "", "", false},
        {"PlayerState", "ShadowBase", "0x1690", "m_ShadowState", "ptr",    "PlayerNetwork", "", "", false},
        {"PlayerState", "XPose",      "0x78",   "ADFIDIPODGK",   "Vector", "PlayerNetwork.HHCBNAPCKHF", "", "", false},

        // ── Avatar ──
        {"Avatar", "AvatarMgr",     "0x4B4", "FOGJNGDMJKJ", "ptr",     "Player", "", "", false},
        {"Avatar", "Avatar",        "0x9C",  "EEAGBKBMBLD", "ptr",     "AvatarManager", "", "", false},
        {"Avatar", "AvatarVisible", "0x95",  "IsVisible",   "bool",    "UmaAvatarSimple", "", "", false},
        {"Avatar", "AvatarData",    "0x14",  "umaData",     "UMAData", "UMAAvatarBase", "", "", false},
        {"Avatar", "AvatarIsTeam",  "0x51",  "isTeammate",  "bool",    "UMAData", "", "", false},

        // ── Camera ──
        {"Camera", "FollowCamera", "0x444", "CHDOHNOEBML",         "ptr",        "Player", "", "", false},
        {"Camera", "Camera",       "0x18",  "FCKFGJMEECI",         "Camera",     "CameraControllerBase", "", "", false},
        {"Camera", "ViewMatrix",   "0xE4",  "FEGAMLIADJE",         "float",      "FollowCamera", "", "", false},
        {"Camera", "CamTransform", "0x258", "MainCameraTransform", "Transform",  "Player", "", "", false},
        {"Camera", "AimRotation",  "0x3F4", "KCFEHMAIINO",         "Quaternion", "Player", "", "", false},

        // ── EspIdentity ──
        {"EspIdentity", "PlayerName",  "0x2D4", "OIAJCBLDHKP",   "string*",      "Player", "", "", false},
        {"EspIdentity", "PlayerID2",   "0x270", "KFMGKCJMCAM",   "uint",         "Player", "", "", false},
        {"EspIdentity", "PlayerData",  "0x48",  "m_PRIDataPool", "IPRIDataPool", "ReplicationEntity", "", "", false},
        {"EspIdentity", "HealthValue", "0x0C",  "",              "float",        "", "", "entity+PlayerData+0x8+0x10+HealthValue", true},

        // ── SilentAim ──
        {"SilentAim", "sAim1", "0x534", "LPEIEILIKGC", "bool",    "Player",      "", "firing gate", false},
        {"SilentAim", "sAim2", "0x930", "GEGFCFDGGGP", "ptr",     "Player",      "", "AimInfo ptr", false},
        {"SilentAim", "sAim3", "0x38",  "BOGOIAMJFDN", "Vector3", "MADMMIICBNN", "", "read: bullet origin", false},
        {"SilentAim", "sAim4", "0x2C",  "NHKKHPLFMNG", "Vector3", "MADMMIICBNN", "", "write: bullet direction", false},

        // ── Visibility ──
        {"Visibility", "HeadCollider",   "0x498", "HECFNHJKOMN", "ptr",      "Player", "", "", false},
        {"Visibility", "LockedCollider", "0x54",  "INICDNFOFJB", "Collider", "AttackableEntity", "", "", false},

        // ── Weapon ──
        {"Weapon", "Weapon",       "0x3E8", "",            "ptr",   "Player",      "ActiveUISightingWeapon", "", false},
        {"Weapon", "WeaponData",   "0x58",  "NOAOCMKGLAH", "ptr",   "GPBDEDFKJNA", "", "", false},
        {"Weapon", "WeaponRecoil", "0x0C",  "EFMCDHABKGP", "float", "OACEDDHKLIM", "", "tangentTheta - write 0", false},
        {"Weapon", "WeaponConfig", "0x64",  "LAEMLAPIAFD", "ptr",   "GPBDEDFKJNA", "", "", false},
        {"Weapon", "WeaponTypeId", "0xA8",  "KDKFDCPBIGE", "int",   "OOIPMACFIFL", "", "", false},

        // ── PlayerAttributes ──
        {"PlayerAttributes", "PlayerAttributes",             "0x4B0", "JKPFFNEMJIF",                          "ptr",   "Player",           "", "", false},
        {"PlayerAttributes", "DeltaRotationPerFrameBySkill", "0x25C", "",                                     "float", "PlayerAttributes", "", "SPINBOT", false},
        {"PlayerAttributes", "SpeedDecreaseWhenSteering",    "0x260", "SpeedDecreaseWhenSteeringUseRealAngle","bool",  "PlayerAttributes", "", "", false},
        {"PlayerAttributes", "RunSpeedUpScale",              "0x1CC", "",                                     "float", "PlayerAttributes", "", "SPEED HACK", false},
        {"PlayerAttributes", "ForceSetRunAndDashSpeed",      "0x258", "",                                     "float", "PlayerAttributes", "", "SPEED HACK ALT", false},
        {"PlayerAttributes", "NoReload",                     "0x99",  "ShootNoReload",                        "bool",  "PlayerAttributes", "", "FAST RELOAD", false},

        // ── Aimkill ──
        {"Aimkill", "AimkillHitInfo",     "0x930", "GEGFCFDGGGP", "ptr",     "Player",      "", "alias of sAim2", false},
        {"Aimkill", "HitObj_GameObject",  "0x0C",  "JMKMBNIBFNA", "ptr",     "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_Collider",    "0x10",  "GHACJPMCEDK", "ptr",     "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_HitLoc",      "0x14",  "GAMMEIDKJHK", "Vector3", "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_Normal",      "0x20",  "JNLGFLFLBHO", "Vector3", "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_RayDir",      "0x2C",  "NHKKHPLFMNG", "Vector3", "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_StartPos",    "0x38",  "BOGOIAMJFDN", "Vector3", "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_Part",        "0x50",  "OJKBBAOPPIN", "enum",    "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_Ignore",      "0x58",  "AAABMPKNDBH", "bool",    "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_OrgStartPos", "0x5C",  "BEMPDPJNILA", "Vector3", "MADMMIICBNN", "", "", false},
        {"Aimkill", "HitObj_SpecHitType", "0x68",  "ACAKHEABPEJ", "short",   "MADMMIICBNN", "", "", false},

        // ── Bones ──
        {"Bones", "Head",          "0x44C", "OLCJOGDHJJJ", "ITransformNode*", "Player", "", "", false},
        {"Bones", "Neck",          "0x454", "HCLMADAFLPD", "ITransformNode*", "Player", "", "", false},
        {"Bones", "Hip",           "0x450", "OLJBCONDGLO", "ITransformNode*", "Player", "", "", false},
        {"Bones", "HipCenter",     "0x45C", "CENAIGAFGAG", "ITransformNode*", "Player", "", "", false},
        {"Bones", "Root",          "0x460", "MPJBGDJJJMJ", "ITransformNode*", "Player", "", "", false},
        {"Bones", "LeftShoulder",  "0x480", "LIBEIIIAGIK", "ITransformNode*", "Player", "", "", false},
        {"Bones", "RightShoulder", "0x484", "HDEPJIBNIIK", "ITransformNode*", "Player", "", "", false},
        {"Bones", "LeftForearm",   "0x494", "FGECMMJKFNC", "ITransformNode*", "Player", "", "", false},
        {"Bones", "RightForearm",  "0x490", "JBACCHNMGNJ", "ITransformNode*", "Player", "", "", false},
        {"Bones", "LeftHand",      "0x48C", "JHIBMHEMJOL", "ITransformNode*", "Player", "", "", false},
        {"Bones", "RightHand",     "0x488", "NJDDAPKPILB", "ITransformNode*", "Player", "", "", false},
        {"Bones", "LeftAnkle",     "0x468", "BMGCHFGEDDA", "ITransformNode*", "Player", "", "", false},
        {"Bones", "RightAnkle",    "0x46C", "AGHJLIMNPJA", "ITransformNode*", "Player", "", "", false},
        {"Bones", "LeftToe",       "0x470", "FDMBKCKMODA", "ITransformNode*", "Player", "", "", false},
        {"Bones", "RightToe",      "0x474", "CKABHDJDMAP", "ITransformNode*", "Player", "", "", false},
    };
}

std::vector<std::string> OffsetUpdater::categories() const {
    std::vector<std::string> cats;
    for (const auto& m : m_mappings) {
        if (std::find(cats.begin(), cats.end(), m.category) == cats.end()) {
            cats.push_back(m.category);
        }
    }
    return cats;
}

const MappingEntry* OffsetUpdater::find_mapping(const std::string& category, const std::string& field_name) const {
    for (const auto& m : m_mappings) {
        if (m.category == category && m.field_name == field_name) return &m;
    }
    return nullptr;
}

bool OffsetUpdater::add_mapping(const MappingEntry& entry) {
    if (entry.category.empty() || entry.field_name.empty()) return false;
    if (find_mapping(entry.category, entry.field_name) != nullptr) return false;
    m_mappings.push_back(entry);
    return true;
}

bool OffsetUpdater::update_mapping(const std::string& category, const std::string& field_name, const MappingEntry& updated) {
    for (auto& m : m_mappings) {
        if (m.category == category && m.field_name == field_name) {
            m = updated;
            return true;
        }
    }
    return false;
}

bool OffsetUpdater::remove_mapping(const std::string& category, const std::string& field_name) {
    auto it = std::remove_if(m_mappings.begin(), m_mappings.end(), [&](const MappingEntry& m) {
        return m.category == category && m.field_name == field_name;
    });
    if (it == m_mappings.end()) return false;
    m_mappings.erase(it, m_mappings.end());
    return true;
}

bool OffsetUpdater::load_mappings_json(const std::string& path, std::string* out_error) {
    try {
        std::ifstream f(to_fs_path(path));
        if (!f.is_open()) {
            if (out_error) *out_error = "Cannot open mappings file: " + path;
            return false;
        }
        json root = json::parse(f);
        std::vector<MappingEntry> loaded;

        auto read_entry = [](const std::string& cat, const std::string& fname, const json& obj) -> MappingEntry {
            MappingEntry e;
            e.category = cat;
            e.field_name = fname;
            e.offset = json_string_or(obj, "offset", "0x0");
            e.obf = json_string_or(obj, "obf");
            e.type = json_string_or(obj, "type", "ptr");
            e.target_class = json_string_or(obj, "target_class");
            e.real_field = json_string_or(obj, "real_field");
            e.note = json_string_or(obj, "note");
            if (obj.contains("skip_verify") && obj["skip_verify"].is_boolean()) {
                e.skip_verify = obj["skip_verify"].get<bool>();
            }
            return e;
        };

        if (root.is_array()) {
            for (const auto& item : root) {
                if (!item.is_object()) continue;
                std::string cat = json_string_or(item, "category", "Custom");
                std::string fname = json_string_or(item, "field_name");
                if (fname.empty()) fname = json_string_or(item, "field");
                if (!fname.empty()) loaded.push_back(read_entry(cat, fname, item));
            }
        } else if (root.is_object()) {
            // Support Python MAPPINGS dict format: { "Category": { "fields": { "Field": { ... } } } }
            for (auto& [cat, cat_val] : root.items()) {
                if (!cat_val.is_object()) continue;
                const json* fields_obj = &cat_val;
                if (cat_val.contains("fields") && cat_val["fields"].is_object()) {
                    fields_obj = &cat_val["fields"];
                }
                for (auto& [fname, fval] : fields_obj->items()) {
                    if (fval.is_object()) {
                        loaded.push_back(read_entry(cat, fname, fval));
                    }
                }
            }
        }

        if (loaded.empty()) {
            if (out_error) *out_error = "No valid mapping entries found in: " + path;
            return false;
        }
        m_mappings = std::move(loaded);
        return true;
    } catch (const std::exception& ex) {
        if (out_error) *out_error = ex.what();
        return false;
    }
}

bool OffsetUpdater::save_mappings_json(const std::string& path, std::string* out_error) const {
    try {
        json arr = json::array();
        for (const auto& m : m_mappings) {
            arr.push_back({
                {"category", m.category},
                {"field_name", m.field_name},
                {"offset", m.offset},
                {"obf", m.obf},
                {"type", m.type},
                {"target_class", m.target_class},
                {"real_field", m.real_field},
                {"note", m.note},
                {"skip_verify", m.skip_verify}
            });
        }
        std::ofstream f(to_fs_path(path));
        if (!f.is_open()) {
            if (out_error) *out_error = "Cannot write mappings file: " + path;
            return false;
        }
        f << arr.dump(2);
        return true;
    } catch (const std::exception& ex) {
        if (out_error) *out_error = ex.what();
        return false;
    }
}

size_t OffsetUpdater::learn_fingerprints(const std::string& old_dump_path, UpdaterProgressCallback progress_cb) {
    m_last_old_dump_path = old_dump_path;
    m_fingerprints = FingerprintLearner().learn(old_dump_path, m_mappings, progress_cb);
    return m_fingerprints.size();
}

bool OffsetUpdater::save_fingerprints(const std::string& path, std::string* out_error) const {
    try {
        json root = json::object();
        for (const auto& [key, fp] : m_fingerprints) {
            json owner_sig = json::array();
            for (const auto& se : fp.owner_sig) {
                owner_sig.push_back({se.offset, se.type});
            }
            root[key] = {
                {"field_key", fp.field_key},
                {"owner_class", fp.owner_class},
                {"owner_kind", fp.owner_kind},
                {"target_offset", fp.target_offset},
                {"field_type", fp.field_type},
                {"normalized_field_type", fp.normalized_field_type},
                {"known_name", fp.known_name.empty() ? json(nullptr) : json(fp.known_name)},
                {"neighbor_types", fp.neighbor_types},
                {"anchor_name", fp.anchor_name.empty() ? json(nullptr) : json(fp.anchor_name)},
                {"anchor_type", fp.anchor_type.empty() ? json(nullptr) : json(fp.anchor_type)},
                {"anchor_delta", fp.has_anchor ? json(fp.anchor_delta) : json(nullptr)},
                {"run_type", fp.run_type.empty() ? json(nullptr) : json(fp.run_type)},
                {"run_ordinal", fp.run_len >= 2 ? json(fp.run_ordinal) : json(nullptr)},
                {"run_len", fp.run_len >= 2 ? json(fp.run_len) : json(nullptr)},
                {"owner_is_obf", fp.owner_is_obf},
                {"owner_sig", fp.owner_is_obf ? owner_sig : json(nullptr)},
                {"owner_field_count", fp.owner_field_count},
                {"learned_ptr_size", fp.learned_ptr_size},
                {"anchor_idx_delta", fp.has_anchor ? json(fp.anchor_idx_delta) : json(nullptr)},
                {"relative_pos", fp.relative_pos}
            };
        }

        std::ofstream f(to_fs_path(path));
        if (!f.is_open()) {
            if (out_error) *out_error = "Cannot write fingerprints file: " + path;
            return false;
        }
        f << root.dump(1);
        return true;
    } catch (const std::exception& ex) {
        if (out_error) *out_error = ex.what();
        return false;
    }
}

bool OffsetUpdater::load_fingerprints(const std::string& path, std::string* out_error) {
    try {
        std::ifstream f(to_fs_path(path));
        if (!f.is_open()) {
            if (out_error) *out_error = "Cannot open fingerprints file: " + path;
            return false;
        }
        json root = json::parse(f);
        if (!root.is_object()) {
            if (out_error) *out_error = "Invalid fingerprints JSON root";
            return false;
        }

        std::unordered_map<std::string, Fingerprint> loaded;
        for (auto& [key, val] : root.items()) {
            if (!val.is_object()) continue;
            Fingerprint fp;
            fp.field_key = json_string_or(val, "field_key", key);
            fp.owner_class = json_string_or(val, "owner_class");
            fp.owner_kind = json_string_or(val, "owner_kind", "class");
            if (val.contains("target_offset") && val["target_offset"].is_number()) {
                fp.target_offset = val["target_offset"].get<uint32_t>();
            }
            fp.field_type = json_string_or(val, "field_type");
            fp.normalized_field_type = json_string_or(val, "normalized_field_type", normalize_type(fp.field_type));
            fp.known_name = json_string_or(val, "known_name");

            if (val.contains("neighbor_types") && val["neighbor_types"].is_array()) {
                for (const auto& nt : val["neighbor_types"]) {
                    if (nt.is_string()) fp.neighbor_types.push_back(nt.get<std::string>());
                }
            }

            fp.anchor_name = json_string_or(val, "anchor_name");
            fp.anchor_type = json_string_or(val, "anchor_type");
            if (val.contains("anchor_delta") && val["anchor_delta"].is_number_integer()) {
                fp.anchor_delta = val["anchor_delta"].get<int64_t>();
                fp.has_anchor = true;
            }

            fp.run_type = json_string_or(val, "run_type");
            if (val.contains("run_ordinal") && val["run_ordinal"].is_number_integer()) {
                fp.run_ordinal = val["run_ordinal"].get<int>();
            }
            if (val.contains("run_len") && val["run_len"].is_number_integer()) {
                fp.run_len = val["run_len"].get<int>();
            }

            if (val.contains("owner_is_obf") && val["owner_is_obf"].is_boolean()) {
                fp.owner_is_obf = val["owner_is_obf"].get<bool>();
            }
            if (val.contains("owner_field_count") && val["owner_field_count"].is_number_unsigned()) {
                fp.owner_field_count = val["owner_field_count"].get<size_t>();
            }
            if (val.contains("learned_ptr_size") && val["learned_ptr_size"].is_number_integer()) {
                fp.learned_ptr_size = val["learned_ptr_size"].get<int>();
            }
            if (val.contains("anchor_idx_delta") && val["anchor_idx_delta"].is_number_integer()) {
                fp.anchor_idx_delta = val["anchor_idx_delta"].get<int>();
            }
            if (val.contains("relative_pos") && val["relative_pos"].is_number()) {
                fp.relative_pos = val["relative_pos"].get<double>();
            }
            if (val.contains("owner_sig") && val["owner_sig"].is_array()) {
                for (const auto& se : val["owner_sig"]) {
                    OwnerSigEntry entry;
                    if (se.is_array() && se.size() >= 2 && se[0].is_number_unsigned() && se[1].is_string()) {
                        entry.offset = se[0].get<uint32_t>();
                        entry.type = se[1].get<std::string>();
                        entry.normalized_type = normalize_type(entry.type);
                        fp.owner_sig.push_back(std::move(entry));
                    } else if (se.is_object()) {
                        entry.offset = se.value("offset", 0u);
                        entry.type = json_string_or(se, "type");
                        entry.normalized_type = normalize_type(entry.type);
                        fp.owner_sig.push_back(std::move(entry));
                    }
                }
            }

            loaded[key] = std::move(fp);
        }

        m_fingerprints = std::move(loaded);
        return true;
    } catch (const std::exception& ex) {
        if (out_error) *out_error = ex.what();
        return false;
    }
}

std::string OffsetUpdater::resolve_libil2cpp_path(const std::string& dump_cs_path) const {
    std::error_code ec;
    auto check_file = [&](const fs::path& p) -> std::string {
        if (!p.empty() && fs::is_regular_file(p, ec) && fs::file_size(p, ec) > 4096) {
            auto u8 = p.u8string();
            return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
        return {};
    };

    if (!m_libil2cpp_path.empty()) {
        if (auto hit = check_file(to_fs_path(m_libil2cpp_path)); !hit.empty()) return hit;
    }
    if (dump_cs_path.empty()) return {};

    fs::path dir = to_fs_path(dump_cs_path).parent_path();
    for (int depth = 0; depth < 3 && !dir.empty(); ++depth) {
        if (auto hit = check_file(dir / "libil2cpp.so"); !hit.empty()) return hit;
        if (!dir.has_parent_path() || dir == dir.parent_path()) break;
        dir = dir.parent_path();
    }
    return {};
}

std::optional<uint64_t> OffsetUpdater::resolve_init_base_from_binary(
    const std::string& dump_cs_path,
    std::string* out_method_desc
) const {
    std::string so_path = resolve_libil2cpp_path(dump_cs_path);
    if (so_path.empty()) return std::nullopt;

    std::ifstream f(to_fs_path(so_path), std::ios::binary | std::ios::ate);
    if (!f.is_open()) return std::nullopt;
    const uint64_t file_size = static_cast<uint64_t>(f.tellg());
    if (file_size < 64) return std::nullopt;

    auto read_bytes = [&](uint64_t off, void* dst, size_t n) -> bool {
        if (off + n > file_size) return false;
        f.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        return static_cast<bool>(f.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(n)));
    };

    uint8_t ehdr[64]{};
    if (!read_bytes(0, ehdr, 64)) return std::nullopt;
    if (ehdr[0] != 0x7F || ehdr[1] != 'E' || ehdr[2] != 'L' || ehdr[3] != 'F') return std::nullopt;

    const uint8_t ei_class = ehdr[4]; // 1 = ELF32, 2 = ELF64
    uint16_t e_machine = 0;
    std::memcpy(&e_machine, ehdr + 18, 2);

    struct PtLoad {
        uint64_t offset = 0;
        uint64_t vaddr = 0;
        uint64_t filesz = 0;
        uint64_t memsz = 0;
    };
    std::vector<PtLoad> loads;

    if (ei_class == 1) {
        uint32_t phoff = 0;
        uint16_t phentsize = 0, phnum = 0;
        std::memcpy(&phoff, ehdr + 28, 4);
        std::memcpy(&phentsize, ehdr + 42, 2);
        std::memcpy(&phnum, ehdr + 44, 2);
        if (phentsize >= 32 && phnum > 0 && phnum < 256) {
            for (uint16_t i = 0; i < phnum; ++i) {
                uint8_t ph[32]{};
                if (!read_bytes(phoff + static_cast<uint64_t>(i) * phentsize, ph, 32)) break;
                uint32_t p_type = 0, p_off = 0, p_va = 0, p_fsz = 0, p_msz = 0;
                std::memcpy(&p_type, ph + 0, 4);
                if (p_type == 1) {
                    std::memcpy(&p_off, ph + 4, 4);
                    std::memcpy(&p_va, ph + 8, 4);
                    std::memcpy(&p_fsz, ph + 16, 4);
                    std::memcpy(&p_msz, ph + 20, 4);
                    loads.push_back({p_off, p_va, p_fsz, p_msz});
                }
            }
        }
    } else if (ei_class == 2) {
        uint64_t phoff = 0;
        uint16_t phentsize = 0, phnum = 0;
        std::memcpy(&phoff, ehdr + 32, 8);
        std::memcpy(&phentsize, ehdr + 54, 2);
        std::memcpy(&phnum, ehdr + 56, 2);
        if (phentsize >= 56 && phnum > 0 && phnum < 256) {
            for (uint16_t i = 0; i < phnum; ++i) {
                uint8_t ph[56]{};
                if (!read_bytes(phoff + static_cast<uint64_t>(i) * phentsize, ph, 56)) break;
                uint32_t p_type = 0;
                std::memcpy(&p_type, ph + 0, 4);
                if (p_type == 1) {
                    PtLoad seg;
                    std::memcpy(&seg.offset, ph + 8, 8);
                    std::memcpy(&seg.vaddr, ph + 16, 8);
                    std::memcpy(&seg.filesz, ph + 32, 8);
                    std::memcpy(&seg.memsz, ph + 40, 8);
                    loads.push_back(seg);
                }
            }
        }
    } else {
        return std::nullopt;
    }

    uint64_t min_vaddr = UINT64_MAX;
    for (const auto& seg : loads) {
        if (seg.vaddr < min_vaddr) min_vaddr = seg.vaddr;
    }
    if (min_vaddr == UINT64_MAX) min_vaddr = 0;

    auto rva_to_file_off = [&](uint64_t rva) -> std::optional<uint64_t> {
        uint64_t va = rva + min_vaddr;
        for (const auto& seg : loads) {
            if (va >= seg.vaddr && va < seg.vaddr + seg.filesz) {
                return seg.offset + (va - seg.vaddr);
            }
        }
        if (rva < file_size) return rva;
        return std::nullopt;
    };

    auto is_valid_rva = [&](uint64_t rva) -> bool {
        uint64_t va = rva + min_vaddr;
        for (const auto& seg : loads) {
            if (va >= seg.vaddr && va < seg.vaddr + seg.memsz) return true;
        }
        return false;
    };

    // Derive target class name from m_init_base_symbol (e.g. "COW.GameFacade_TypeInfo" -> "COW.GameFacade")
    std::string target_cls_name = m_init_base_symbol;
    if (target_cls_name.ends_with("_TypeInfo")) {
        target_cls_name.resize(target_cls_name.size() - 9);
    }

    const ParsedClass* cls = m_parser.find_class(target_cls_name);
    if (!cls) cls = m_parser.find_class("COW.GameFacade");
    if (!cls) cls = m_parser.find_class("GameFacade");
    if (!cls || cls->static_methods.empty()) return std::nullopt;

    std::unordered_map<uint64_t, int> votes;
    size_t scanned_methods = 0;
    constexpr size_t kInsnsToScan = 64; // 256 bytes per method

    for (const auto& m : cls->static_methods) {
        uint64_t m_off = m.file_offset;
        if (auto mapped = rva_to_file_off(m.rva)) m_off = *mapped;
        if (m_off == 0 || m_off + 32 > file_size) continue;

        size_t max_bytes = static_cast<size_t>(std::min<uint64_t>(kInsnsToScan * 4, file_size - m_off));
        size_t n_insns = max_bytes / 4;
        std::vector<uint32_t> words(n_insns);
        if (!read_bytes(m_off, words.data(), n_insns * 4)) continue;
        ++scanned_methods;

        if (ei_class == 1 && e_machine == 0x28) {
            // ARM32 PIC TypeInfo patterns
            bool has_movw[16]{};
            bool has_movt[16]{};
            uint16_t movw_v[16]{};
            uint16_t movt_v[16]{};

            auto check_typeinfo_use = [&](size_t from_idx, uint32_t ti_ptr_reg, uint64_t cand_rva) {
                if (!is_valid_rva(cand_rva)) return;
                int weight = 0;
                size_t lim = std::min(n_insns, from_idx + 12);
                for (size_t k = from_idx + 1; k < lim; ++k) {
                    uint32_t wk = words[k];
                    // LDR Rx, [ti_ptr_reg] (immediate offset 0)
                    if ((wk & 0xFFFF0FFF) == (0xE5900000u | (ti_ptr_reg << 16))) {
                        uint32_t cls_reg = (wk >> 12) & 0xF;
                        weight = std::max(weight, 2);
                        size_t lim2 = std::min(n_insns, k + 12);
                        for (size_t p = k + 1; p < lim2; ++p) {
                            uint32_t wp = words[p];
                            if ((wp & 0xFFF00000u) == 0xE5900000u && ((wp >> 16) & 0xF) == cls_reg) {
                                uint32_t imm = wp & 0xFFF;
                                // 32-bit Il2CppClass: static_fields = 0x5C, cctor_finished = 0x74
                                if (imm == 0x5C || imm == 0x74) {
                                    weight = 20;
                                    break;
                                }
                            }
                        }
                        if (weight >= 20) break;
                    }
                }
                if (weight > 0) {
                    votes[cand_rva] += weight;
                }
            };

            for (size_t i = 0; i < n_insns; ++i) {
                uint32_t insn = words[i];
                uint64_t rva_i = m.rva + i * 4;

                // Track MOVW / MOVT
                if ((insn & 0xFFF00000u) == 0xE3000000u) {
                    uint32_t rd = (insn >> 12) & 0xF;
                    movw_v[rd] = static_cast<uint16_t>(((insn >> 4) & 0xF000) | (insn & 0xFFF));
                    has_movw[rd] = true;
                    has_movt[rd] = false;
                } else if ((insn & 0xFFF00000u) == 0xE3400000u) {
                    uint32_t rd = (insn >> 12) & 0xF;
                    movt_v[rd] = static_cast<uint16_t>(((insn >> 4) & 0xF000) | (insn & 0xFFF));
                    has_movt[rd] = true;
                } else if ((insn & 0xFFFF0FF0u) == 0xE08F0000u) {
                    // ADD Rd, PC, Rm
                    uint32_t rm = insn & 0xF;
                    uint32_t rd = (insn >> 12) & 0xF;
                    if (has_movw[rm] && has_movt[rm]) {
                        int32_t disp = static_cast<int32_t>((static_cast<uint32_t>(movt_v[rm]) << 16) | movw_v[rm]);
                        int64_t cand = static_cast<int64_t>(rva_i + 8) + disp;
                        if (cand > 0) check_typeinfo_use(i, rd, static_cast<uint64_t>(cand));
                    }
                }

                // LDR Rd, [PC, #imm12]
                if ((insn & 0xFFFF0000u) == 0xE59F0000u) {
                    uint32_t rd = (insn >> 12) & 0xF;
                    uint32_t imm12 = insn & 0xFFF;
                    auto lit_off = rva_to_file_off(rva_i + 8 + imm12);
                    if (!lit_off.has_value()) continue;
                    int32_t disp = 0;
                    if (!read_bytes(*lit_off, &disp, 4)) continue;

                    size_t lim = std::min(n_insns, i + 5);
                    for (size_t j = i + 1; j < lim; ++j) {
                        uint32_t wj = words[j];
                        uint64_t rva_j = m.rva + j * 4;
                        // Indirect PIC: LDR Rd2, [PC, Rd]  OR  Direct PIC: ADD Rd2, PC, Rd
                        if (((wj & 0xFFFF0FF0u) == 0xE79F0000u || (wj & 0xFFFF0FF0u) == 0xE08F0000u) &&
                            (wj & 0xF) == rd) {
                            uint32_t rd2 = (wj >> 12) & 0xF;
                            int64_t cand = static_cast<int64_t>(rva_j + 8) + disp;
                            if (cand > 0) check_typeinfo_use(j, rd2, static_cast<uint64_t>(cand));
                            break;
                        }
                    }
                }
            }
        } else if (ei_class == 2 && e_machine == 0xB7) {
            // ARM64 ADRP + LDR [Xn, #uimm*8]
            bool has_adrp[32]{};
            uint64_t adrp_page[32]{};

            for (size_t i = 0; i < n_insns; ++i) {
                uint32_t insn = words[i];
                uint64_t rva_i = m.rva + i * 4;

                if ((insn & 0x9F000000u) == 0x90000000u) {
                    uint32_t rd = insn & 0x1F;
                    uint64_t imm21 = (((insn >> 5) & 0x7FFFFULL) << 2) | ((insn >> 29) & 0x3ULL);
                    int64_t simm = static_cast<int64_t>(imm21 << 43) >> 43;
                    adrp_page[rd] = static_cast<uint64_t>(static_cast<int64_t>(rva_i & ~0xFFFULL) + (simm << 12));
                    has_adrp[rd] = true;
                } else if ((insn & 0xFFC00000u) == 0xF9400000u) {
                    uint32_t rn = (insn >> 5) & 0x1F;
                    uint32_t rt = insn & 0x1F;
                    uint64_t uimm = ((insn >> 10) & 0xFFFULL) * 8ULL;
                    if (has_adrp[rn]) {
                        uint64_t cand_rva = adrp_page[rn] + uimm;
                        if (is_valid_rva(cand_rva)) {
                            int weight = 2;
                            size_t lim = std::min(n_insns, i + 12);
                            for (size_t k = i + 1; k < lim; ++k) {
                                uint32_t wk = words[k];
                                if ((wk & 0xFFC00000u) == 0xF9400000u && ((wk >> 5) & 0x1F) == rt) {
                                    uint64_t kuimm = ((wk >> 10) & 0xFFFULL) * 8ULL;
                                    if (kuimm == 0xB8) { // 64-bit Il2CppClass.static_fields
                                        weight = 20;
                                        break;
                                    }
                                } else if ((wk & 0xFFC00000u) == 0xB9400000u && ((wk >> 5) & 0x1F) == rt) {
                                    uint64_t kuimm = ((wk >> 10) & 0xFFFULL) * 4ULL;
                                    if (kuimm == 0xE0 || kuimm == 0xE4 || kuimm == 0xD8) { // cctor_finished
                                        weight = 20;
                                        break;
                                    }
                                }
                            }
                            votes[cand_rva] += weight;
                        }
                    }
                    has_adrp[rt] = false;
                }
            }
        }
    }

    uint64_t best_rva = 0;
    int best_votes = 0;
    for (const auto& [rva, v] : votes) {
        if (v > best_votes) {
            best_votes = v;
            best_rva = rva;
        }
    }
    if (best_votes >= 20 && best_rva > 0) {
        if (out_method_desc) {
            *out_method_desc = "libil2cpp.so (" + cls->full_name + ", " +
                               std::to_string(scanned_methods) + " methods, score=" +
                               std::to_string(best_votes) + ")";
        }
        return best_rva;
    }
    return std::nullopt;
}

std::string OffsetUpdater::resolve_script_json_path(const std::string& dump_cs_path, const std::string& explicit_path) const {
    if (!explicit_path.empty()) return explicit_path;
    if (dump_cs_path.empty()) return {};
    std::error_code ec;
    fs::path sibling = to_fs_path(dump_cs_path).parent_path() / "script.json";
    if (fs::exists(sibling, ec) && fs::file_size(sibling, ec) > 10) {
        auto u8 = sibling.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    return {};
}

void OffsetUpdater::maybe_load_script_json(
    const std::string& dump_cs_path,
    const std::string& explicit_path,
    UpdaterProgressCallback progress_cb
) {
    m_script_json = ScriptJsonResult{};
    std::string sj_path = resolve_script_json_path(dump_cs_path, explicit_path);
    if (sj_path.empty()) return;

    std::error_code ec;
    if (!fs::exists(to_fs_path(sj_path), ec) || fs::file_size(to_fs_path(sj_path), ec) <= 2) {
        return;
    }

    m_script_json = ScriptJsonParser::parse(sj_path, m_init_base_symbol, [&](float frac, const std::string& msg) {
        if (progress_cb) progress_cb(0.80f + 0.15f * frac, msg);
    });
}

std::optional<std::pair<std::string, std::string>> OffsetUpdater::find_mapping_field_in_parser(
    const MappingEntry& entry
) const {
    if (entry.target_class.empty()) return std::nullopt;

    auto try_name = [&](const std::string& fname) -> std::optional<std::pair<std::string, std::string>> {
        if (fname.empty()) return std::nullopt;
        std::string found_cls;
        // 1. Exact class first
        if (auto off = m_parser.find_field_offset(entry.target_class, fname, false, &found_cls)) {
            return std::make_pair(*off, found_cls);
        }
        // 2. Inheritance fallback
        if (auto off = m_parser.find_field_offset(entry.target_class, fname, true, &found_cls)) {
            return std::make_pair(*off, found_cls);
        }
        return std::nullopt;
    };

    if (auto hit = try_name(entry.obf)) return hit;
    if (auto hit = try_name(entry.field_name)) return hit;
    if (auto hit = try_name(entry.real_field)) return hit;
    return std::nullopt;
}

bool OffsetUpdater::analyze(
    const std::string& dump_cs_path,
    const std::string& script_json_path,
    UpdaterProgressCallback progress_cb
) {
    m_results.clear();
    m_result_index.clear();
    m_warnings.clear();
    m_last_dump_path = dump_cs_path;
    m_last_was_hybrid = false;

    if (!m_parser.parse(dump_cs_path, [&](float frac, const std::string& msg) {
        if (progress_cb) progress_cb(frac * 0.78f, msg);
    })) {
        for (const auto& e : m_parser.errors()) m_warnings.push_back(e);
        return false;
    }

    maybe_load_script_json(dump_cs_path, script_json_path, progress_cb);
    std::string bin_init_desc;
    if (!m_script_json.init_base_address.has_value()) {
        if (auto bin_ib = resolve_init_base_from_binary(dump_cs_path, &bin_init_desc)) {
            m_script_json.init_base_address = *bin_ib;
            m_script_json.init_base_symbol = m_init_base_symbol;
        }
    }
    if (progress_cb) progress_cb(0.95f, "Resolving mapped offsets...");

    for (const auto& m : m_mappings) {
        OffsetResultRow row;
        row.key = m.category + "::" + m.field_name;
        row.category = m.category;
        row.field_name = m.field_name;
        row.old_offset = m.offset;
        row.obf_name = m.obf;
        row.target_class = m.target_class;
        row.note = m.note;

        auto old_val = parse_hex_offset(m.offset);

        // Special handling for InitBase via script.json or libil2cpp.so binary scan
        if (m.field_name == "InitBase" || (m.type == "const" && m.target_class.empty())) {
            if (m_script_json.init_base_address.has_value()) {
                row.new_offset = format_hex(*m_script_json.init_base_address);
                row.resolved_class = m_script_json.init_base_symbol;
                row.source = bin_init_desc.empty() ? "SCRIPT" : "BINARY";
                row.confidence = bin_init_desc.empty() ? 1.0 : 0.99;
                row.reason = bin_init_desc.empty()
                                 ? ("script.json " + m_script_json.init_base_symbol)
                                 : bin_init_desc;
                if (old_val.has_value() && *old_val == *m_script_json.init_base_address) {
                    row.analyze_status = AnalyzeStatus::Ok;
                    row.hybrid_status = HybridStatus::High;
                } else {
                    row.analyze_status = AnalyzeStatus::Changed;
                    row.hybrid_status = HybridStatus::High;
                    row.moved = true;
                }
            } else {
                row.analyze_status = AnalyzeStatus::Skip;
                row.hybrid_status = HybridStatus::Miss;
                row.source = "-";
                row.reason = m_script_json.loaded ? "InitBase symbol not found in script.json"
                                                  : "No script.json provided";
            }
            m_result_index[row.key] = m_results.size();
            m_results.push_back(std::move(row));
            continue;
        }

        // Skip-verify entries without obf name: still try exact name + inheritance lookup first
        if (m.skip_verify && m.obf.empty()) {
            if (auto hit = find_mapping_field_in_parser(m)) {
                row.new_offset = hit->first;
                row.resolved_class = hit->second;
                row.source = "NAME";
                row.confidence = 1.0;
                row.reason = "verified by name in " + hit->second;
                auto new_val = parse_hex_offset(row.new_offset);
                if (old_val.has_value() && new_val.has_value() && *old_val == *new_val) {
                    row.analyze_status = AnalyzeStatus::Ok;
                } else {
                    row.analyze_status = AnalyzeStatus::Changed;
                    row.moved = true;
                }
                row.hybrid_status = HybridStatus::High;
            } else {
                row.analyze_status = AnalyzeStatus::Skip;
                row.hybrid_status = HybridStatus::Miss;
                row.reason = "No obfuscated name - manually verified";
            }
            m_result_index[row.key] = m_results.size();
            m_results.push_back(std::move(row));
            continue;
        }

        if (auto hit = find_mapping_field_in_parser(m)) {
            row.new_offset = hit->first;
            row.resolved_class = hit->second;
            row.source = "NAME";
            row.confidence = 1.0;
            row.reason = (hit->second == m.target_class)
                             ? ("name in " + hit->second)
                             : ("inherited from " + hit->second);
            auto new_val = parse_hex_offset(row.new_offset);
            if (old_val.has_value() && new_val.has_value() && *old_val == *new_val) {
                row.analyze_status = AnalyzeStatus::Ok;
            } else {
                row.analyze_status = AnalyzeStatus::Changed;
                row.moved = true;
            }
            row.hybrid_status = HybridStatus::High;
        } else {
            row.analyze_status = AnalyzeStatus::NotFound;
            row.hybrid_status = HybridStatus::Miss;
            row.reason = "not found in " + (m.target_class.empty() ? std::string("<none>") : m.target_class);
            m_warnings.push_back(row.key + " (" + (m.obf.empty() ? std::string("no obf") : m.obf) + ") - not found");
        }

        m_result_index[row.key] = m_results.size();
        m_results.push_back(std::move(row));
    }

    if (progress_cb) progress_cb(1.0f, "Analysis complete.");
    return true;
}

bool OffsetUpdater::hybrid_scan(
    const std::string& new_dump_path,
    const std::string& script_json_path,
    UpdaterProgressCallback progress_cb
) {
    m_results.clear();
    m_result_index.clear();
    m_warnings.clear();
    m_last_dump_path = new_dump_path;
    m_last_was_hybrid = true;

    if (!m_parser.parse(new_dump_path, [&](float frac, const std::string& msg) {
        if (progress_cb) progress_cb(frac * 0.70f, msg);
    })) {
        for (const auto& e : m_parser.errors()) m_warnings.push_back(e);
        return false;
    }

    maybe_load_script_json(new_dump_path, script_json_path, progress_cb);
    std::string bin_init_desc;
    if (!m_script_json.init_base_address.has_value()) {
        if (auto bin_ib = resolve_init_base_from_binary(new_dump_path, &bin_init_desc)) {
            m_script_json.init_base_address = *bin_ib;
            m_script_json.init_base_symbol = m_init_base_symbol;
        }
    }

    if (!m_fingerprints.empty()) {
        int learned_ptr = m_fingerprints.begin()->second.learned_ptr_size;
        if (learned_ptr > 0 && learned_ptr != m_parser.pointer_size()) {
            m_warnings.push_back(
                "Architecture mismatch: fingerprints learned from " +
                std::to_string(learned_ptr * 8) + "-bit dump, scanning " +
                std::to_string(m_parser.pointer_size() * 8) +
                "-bit dump (cross-arch scaling enabled)."
            );
        }
    }

    FingerprintMatcher matcher;
    matcher.set_parser(&m_parser);

    // Pre-resolve obfuscated owner classes so field-type cross-references (e.g. WeaponConfig -> OOIPMACFIFL)
    // can match the resolved obfuscated type with full confidence.
    for (const auto& [fk, fp] : m_fingerprints) {
        if (fp.owner_is_obf) {
            matcher.match_one(fp);
        }
    }

    const size_t total_m = m_mappings.size();
    for (size_t i = 0; i < total_m; ++i) {
        const auto& m = m_mappings[i];
        if (progress_cb && (i % 8 == 0 || i + 1 == total_m)) {
            float frac = 0.85f + 0.15f * (static_cast<float>(i + 1) / static_cast<float>(std::max<size_t>(1, total_m)));
            progress_cb(frac, "Hybrid scanning (" + std::to_string(i + 1) + "/" + std::to_string(total_m) + ")...");
        }

        OffsetResultRow row;
        row.key = m.category + "::" + m.field_name;
        row.category = m.category;
        row.field_name = m.field_name;
        row.old_offset = m.offset;
        row.obf_name = m.obf;
        row.target_class = m.target_class;
        row.note = m.note;

        auto old_val = parse_hex_offset(m.offset);

        // Engine 0: script.json or libil2cpp.so binary InitBase
        if (m.field_name == "InitBase" || (m.type == "const" && m.target_class.empty())) {
            if (m_script_json.init_base_address.has_value()) {
                row.new_offset = format_hex(*m_script_json.init_base_address);
                row.resolved_class = m_script_json.init_base_symbol;
                row.confidence = bin_init_desc.empty() ? 1.0 : 0.99;
                row.source = bin_init_desc.empty() ? "SCRIPT" : "BINARY";
                row.reason = bin_init_desc.empty()
                                 ? ("script.json " + m_script_json.init_base_symbol)
                                 : bin_init_desc;
                row.hybrid_status = HybridStatus::High;
                row.moved = (!old_val.has_value() || *old_val != *m_script_json.init_base_address);
                row.analyze_status = row.moved ? AnalyzeStatus::Changed : AnalyzeStatus::Ok;
            } else {
                row.hybrid_status = HybridStatus::Miss;
                row.analyze_status = AnalyzeStatus::Skip;
                row.reason = m_script_json.loaded ? "InitBase not in script.json" : "No script.json";
            }
            m_result_index[row.key] = m_results.size();
            m_results.push_back(std::move(row));
            continue;
        }

        // Engine 0b: StaticClass runtime offset (0x5C on 32-bit IL2CPP, 0xB8 on 64-bit IL2CPP)
        if (m.field_name == "StaticClass" && m.target_class.empty()) {
            uint64_t sc_val = (m_parser.pointer_size() == 8) ? 0xB8 : 0x5C;
            row.new_offset = format_hex(sc_val);
            row.resolved_class = "Il2CppClass";
            row.confidence = 1.0;
            row.source = "ARCH";
            row.reason = std::to_string(m_parser.pointer_size() * 8) + "-bit Il2CppClass.static_fields";
            row.hybrid_status = HybridStatus::High;
            row.moved = (!old_val.has_value() || *old_val != sc_val);
            row.analyze_status = row.moved ? AnalyzeStatus::Changed : AnalyzeStatus::Ok;
            m_result_index[row.key] = m_results.size();
            m_results.push_back(std::move(row));
            continue;
        }

        // Engine 1: Exact name (with inheritance fallback!)
        if (auto hit = find_mapping_field_in_parser(m)) {
            row.new_offset = hit->first;
            row.resolved_class = hit->second;
            row.confidence = 1.0;
            row.source = "NAME";
            row.reason = !m.obf.empty()
                             ? ("obf " + m.obf + (hit->second != m.target_class ? (" (base " + hit->second + ")") : ""))
                             : ("name " + m.field_name);
        }

        // Engine 2: Structural Fingerprint fallback
        if (row.new_offset.empty()) {
            auto fp_it = m_fingerprints.find(row.key);
            if (fp_it != m_fingerprints.end()) {
                FingerprintMatchResult mr = matcher.match_one(fp_it->second);
                if (mr.found) {
                    row.new_offset = mr.offset_hex;
                    row.resolved_class = mr.resolved_owner;
                    row.confidence = mr.confidence;
                    row.source = mr.source;
                    row.candidates = std::move(mr.candidates);
                    row.reason = std::move(mr.reason);
                } else {
                    row.reason = std::move(mr.reason);
                }
            } else if (m.skip_verify) {
                row.reason = "manual chain offset (no fingerprint)";
            } else if (m_fingerprints.empty()) {
                row.reason = "no fingerprints loaded";
            } else {
                row.reason = "no fingerprint for " + row.key;
            }
        }

        // Classify Hybrid & Analyze status
        if (row.new_offset.empty()) {
            row.hybrid_status = HybridStatus::Miss;
            row.analyze_status = m.skip_verify ? AnalyzeStatus::Skip : AnalyzeStatus::NotFound;
            if (!m.skip_verify) {
                m_warnings.push_back(row.key + " - " + row.reason);
            }
        } else {
            if (row.confidence >= HIGH_CONF) row.hybrid_status = HybridStatus::High;
            else if (row.confidence >= MID_CONF) row.hybrid_status = HybridStatus::Mid;
            else row.hybrid_status = HybridStatus::Low;

            auto new_val = parse_hex_offset(row.new_offset);
            row.moved = (old_val.has_value() && new_val.has_value() && *old_val != *new_val);
            row.analyze_status = row.moved ? AnalyzeStatus::Changed : AnalyzeStatus::Ok;
        }

        m_result_index[row.key] = m_results.size();
        m_results.push_back(std::move(row));
    }

    if (progress_cb) progress_cb(1.0f, "Hybrid scan complete.");
    return true;
}

bool OffsetUpdater::override_result_offset(
    const std::string& field_key,
    const std::string& new_offset_hex,
    const std::string& note
) {
    auto it = m_result_index.find(field_key);
    if (it == m_result_index.end()) return false;
    auto val = parse_hex_offset(new_offset_hex);
    if (!val.has_value()) return false;

    OffsetResultRow& row = m_results[it->second];
    row.new_offset = format_hex(*val);
    row.user_overridden = true;
    row.source = "MANUAL";
    row.confidence = 1.0;
    row.hybrid_status = HybridStatus::High;
    row.reason = note;

    auto old_val = parse_hex_offset(row.old_offset);
    row.moved = (old_val.has_value() && *old_val != *val);
    row.analyze_status = row.moved ? AnalyzeStatus::Changed : AnalyzeStatus::Ok;
    return true;
}

const OffsetResultRow* OffsetUpdater::find_result(const std::string& field_key) const {
    auto it = m_result_index.find(field_key);
    if (it == m_result_index.end()) return nullptr;
    return &m_results[it->second];
}

AnalysisSummary OffsetUpdater::summary() const {
    AnalysisSummary s;
    s.total = m_results.size();
    for (const auto& r : m_results) {
        switch (r.analyze_status) {
            case AnalyzeStatus::Ok:       ++s.ok; break;
            case AnalyzeStatus::Changed:  ++s.changed; break;
            case AnalyzeStatus::NotFound: ++s.not_found; break;
            case AnalyzeStatus::Skip:     ++s.skip; break;
        }
        if (r.source == "NAME") ++s.name_hits;
        else if (r.source == "FP") ++s.fp_hits;
        else if (r.source == "SCRIPT" || r.source == "BINARY") ++s.script_hits;

        switch (r.hybrid_status) {
            case HybridStatus::High: ++s.high; break;
            case HybridStatus::Mid:  ++s.mid; break;
            case HybridStatus::Low:  ++s.low; break;
            case HybridStatus::Miss: ++s.miss; break;
        }
        if (r.moved) ++s.moved;
    }
    return s;
}

// ============================================================================
//  Code & Report Generators (NEVER emit "???" - always valid C++!)
// ============================================================================

std::string OffsetUpdater::generate_offsets_h_text(bool hybrid_mode) const {
    std::ostringstream out;
    if (hybrid_mode) {
        out << "// Offsets.h — HYBRID (name + fingerprint + script.json) generated\n";
        out << "// Generated: " << current_timestamp() << "\n";
        out << "// HIGH (>=0.90) / MANUAL = new value auto-written.\n";
        out << "// MID/LOW/MISS = baseline value kept with // REVIEW comment so this file always compiles.\n";
    } else {
        out << "// Offsets.h — AUTO-GENERATED by Snoopology Offset Updater\n";
        out << "// Generated: " << current_timestamp() << "\n";
        out << "// Unresolved entries keep baseline fallback with // NOT_FOUND or // SKIP so this file always compiles.\n";
    }
    out << "#pragma once\n";
    out << "#include <cstdint>\n\n";
    out << "namespace Off\n{\n";

    for (const auto& cat : categories()) {
        out << "    // --- " << cat << " ---\n";
        for (const auto& m : m_mappings) {
            if (m.category != cat) continue;
            std::string key = m.category + "::" + m.field_name;
            const OffsetResultRow* r = find_result(key);

            std::string val = m.offset.empty() ? "0x0" : m.offset;
            std::string comment;

            if (r) {
                if (hybrid_mode) {
                    if ((r->hybrid_status == HybridStatus::High || r->user_overridden) && !r->new_offset.empty()) {
                        val = r->new_offset;
                        std::string disp_name = !m.obf.empty() ? m.obf : (!m.real_field.empty() ? m.real_field : m.field_name);
                        std::ostringstream cs;
                        cs << "  // [" << disp_name << "] "
                           << r->source << " " << std::fixed << std::setprecision(2) << r->confidence;
                        if (r->moved) cs << "  MOVED " << m.offset;
                        comment = cs.str();
                    } else {
                        val = m.offset.empty() ? "0x0" : m.offset;
                        std::string cand = !r->candidates.empty()
                                               ? r->candidates.front().offset_hex
                                               : (!r->new_offset.empty() ? r->new_offset : "none");
                        std::string disp_name = !m.obf.empty() ? m.obf : (!m.real_field.empty() ? m.real_field : m.field_name);
                        std::ostringstream cs;
                        cs << "  // REVIEW conf=" << std::fixed << std::setprecision(2) << r->confidence
                           << " cand=" << cand << " [" << disp_name << "]";
                        comment = cs.str();
                    }
                } else {
                    if (r->analyze_status == AnalyzeStatus::Ok || r->analyze_status == AnalyzeStatus::Changed) {
                        val = r->new_offset.empty() ? val : r->new_offset;
                        if (!m.obf.empty()) comment += "  // [" + m.obf + "]";
                        else if (!r->resolved_class.empty()) comment += "  // [" + r->resolved_class + "]";
                        if (r->analyze_status == AnalyzeStatus::Changed) {
                            if (comment.empty()) comment = "  //";
                            comment += "  WAS " + m.offset;
                        }
                    } else if (r->analyze_status == AnalyzeStatus::Skip) {
                        comment = "  // SKIP (kept baseline)";
                        if (!m.obf.empty()) comment += " [" + m.obf + "]";
                    } else {
                        comment = "  // NOT_FOUND (kept baseline)";
                        if (!m.obf.empty()) comment += " [" + m.obf + "]";
                    }
                }
            } else {
                comment = "  // NOT_FOUND (not analyzed, kept baseline)";
            }

            // Guarantee val is a valid hex literal (never "???")
            if (!parse_hex_offset(val).has_value()) {
                val = "0x0";
            }

            out << "    inline constexpr uint32_t " << std::left << std::setw(30) << m.field_name
                << " = " << std::setw(12) << val << ";" << comment << "\n";
        }
        out << "\n";
    }

    out << "}\n";
    return out.str();
}

std::string OffsetUpdater::generate_bones_h_text(bool hybrid_mode) const {
    std::ostringstream out;
    out << "// Bones.h — AUTO-GENERATED by Snoopology Offset Updater\n";
    out << "// Generated: " << current_timestamp() << "\n";
    out << "#pragma once\n";
    out << "#include <cstdint>\n\n";
    out << "namespace Bone\n{\n";
    out << "    // All skeleton bone offsets\n";

    std::vector<std::string> bone_names;
    for (const auto& m : m_mappings) {
        if (m.category != "Bones") continue;
        bone_names.push_back(m.field_name);
        std::string key = "Bones::" + m.field_name;
        const OffsetResultRow* r = find_result(key);
        std::string val = m.offset.empty() ? "0x0" : m.offset;
        std::string comment = m.obf.empty() ? "" : ("  // " + m.obf);

        if (r) {
            if (hybrid_mode) {
                if ((r->hybrid_status == HybridStatus::High || r->user_overridden) && !r->new_offset.empty()) {
                    val = r->new_offset;
                    std::ostringstream cs;
                    cs << "  // " << (m.obf.empty() ? m.field_name : m.obf)
                       << " [" << r->source << " " << std::fixed << std::setprecision(2) << r->confidence << "]";
                    if (r->moved) cs << " WAS " << m.offset;
                    comment = cs.str();
                } else {
                    std::string cand = !r->candidates.empty()
                                           ? r->candidates.front().offset_hex
                                           : (!r->new_offset.empty() ? r->new_offset : "none");
                    std::ostringstream cs;
                    cs << "  // REVIEW conf=" << std::fixed << std::setprecision(2) << r->confidence
                       << " cand=" << cand << " [" << m.obf << "]";
                    comment = cs.str();
                }
            } else {
                if (r->analyze_status == AnalyzeStatus::Ok || r->analyze_status == AnalyzeStatus::Changed) {
                    val = r->new_offset.empty() ? val : r->new_offset;
                    if (r->analyze_status == AnalyzeStatus::Changed) {
                        comment += "  WAS " + m.offset;
                    }
                } else if (r->analyze_status == AnalyzeStatus::Skip) {
                    comment += "  // SKIP";
                } else {
                    comment += "  // NOT_FOUND";
                }
            }
        }
        if (!parse_hex_offset(val).has_value()) val = "0x0";

        out << "    inline constexpr uint32_t " << std::left << std::setw(15) << m.field_name
            << " = " << val << ";" << comment << "\n";
    }

    out << "\n    // Lookup table for aimbot bone selector\n";
    out << "    inline constexpr uint32_t AimBones[] = {\n";
    out << "        Head, Neck, Hip, Root, 0xFFFF\n";
    out << "    };\n\n";
    out << "    inline const char* AimBoneNames[] = {\n";
    out << "        \"Head\", \"Neck\", \"Hip\", \"Root\", \"Chest\"\n";
    out << "    };\n\n";
    out << "    inline constexpr int AimBoneCount = 5;\n\n";
    out << "    // Full skeleton bone list (for ESP bone reading)\n";
    out << "    inline constexpr uint32_t AllSkeleton[] = {\n";
    out << "        ";
    for (size_t i = 0; i < bone_names.size(); ++i) {
        if (i > 0) {
            out << ", ";
            if (i % 5 == 0) out << "\n        ";
        }
        out << bone_names[i];
    }
    out << "\n    };\n\n";
    out << "    inline constexpr int SkeletonCount = " << bone_names.size() << ";\n";
    out << "}\n";
    return out.str();
}

std::string OffsetUpdater::generate_changed_only_text() const {
    std::ostringstream out;
    out << "// CHANGED OFFSETS SUMMARY\n";
    out << "// Generated: " << current_timestamp() << "\n\n";

    size_t count = 0;
    for (const auto& r : m_results) {
        if (!r.moved && r.analyze_status != AnalyzeStatus::Changed) continue;
        ++count;
        out << std::left << std::setw(36) << r.key
            << std::setw(12) << r.old_offset
            << " -> " << std::setw(12) << r.effective_offset(false)
            << "  [" << r.source << " " << std::fixed << std::setprecision(2) << r.confidence << "] "
            << r.reason << "\n";
    }
    if (count == 0) {
        out << "No offset changes detected.\n";
    }
    return out.str();
}

std::string OffsetUpdater::generate_report_text(bool hybrid_mode) const {
    AnalysisSummary s = summary();
    std::ostringstream out;

    out << std::string(74, '=') << "\n";
    out << (hybrid_mode ? "HYBRID PATTERN SCAN REPORT\n" : "OFFSET UPDATE REPORT\n");
    out << "Generated: " << current_timestamp() << "\n";
    if (!m_last_old_dump_path.empty() && hybrid_mode) {
        out << "OLD dump:  " << m_last_old_dump_path << "\n";
    }
    if (!m_last_dump_path.empty()) {
        out << "Dump:      " << m_last_dump_path << "\n";
    }
    if (m_script_json.loaded) {
        out << "script.json: " << m_script_json.path
            << " (metadata=" << m_script_json.metadata_count;
        if (m_script_json.init_base_address.has_value()) {
            out << ", InitBase=" << format_hex(*m_script_json.init_base_address)
                << " via " << m_script_json.init_base_symbol;
        } else {
            out << ", InitBase=NOT_FOUND";
        }
        out << ")\n";
    }
    out << std::string(74, '=') << "\n\n";

    out << "Total offsets checked: " << s.total << "\n";
    out << "  OK (match):         " << s.ok << "\n";
    out << "  CHANGED:            " << s.changed << "\n";
    out << "  NOT FOUND:          " << s.not_found << "\n";
    out << "  SKIP:               " << s.skip << "\n";

    if (hybrid_mode) {
        out << "\nHybrid Confidence Breakdown:\n";
        out << "  NAME=" << s.name_hits << "  FP=" << s.fp_hits << "  SCRIPT=" << s.script_hits
            << "  |  HIGH(>=0.90)=" << s.high << "  MID=" << s.mid
            << "  LOW=" << s.low << "  MISS=" << s.miss << "  MOVED=" << s.moved << "\n";
    }
    out << "\n";

    if (hybrid_mode) {
        out << std::left << std::setw(34) << "FIELD"
            << std::right << std::setw(10) << "OLD"
            << std::setw(10) << "NEW"
            << std::setw(7) << "CONF" << "  "
            << std::left << std::setw(7) << "SRC"
            << "STATUS / CANDIDATES\n";
        out << std::string(74, '-') << "\n";

        std::vector<const OffsetResultRow*> sorted;
        sorted.reserve(m_results.size());
        for (const auto& r : m_results) sorted.push_back(&r);
        std::sort(sorted.begin(), sorted.end(), [](const OffsetResultRow* a, const OffsetResultRow* b) {
            if (a->hybrid_status != b->hybrid_status) {
                return static_cast<int>(a->hybrid_status) > static_cast<int>(b->hybrid_status);
            }
            return a->key < b->key;
        });

        for (const auto* r : sorted) {
            std::string st;
            switch (r->hybrid_status) {
                case HybridStatus::High: st = "HIGH"; break;
                case HybridStatus::Mid:  st = "MID"; break;
                case HybridStatus::Low:  st = "LOW"; break;
                case HybridStatus::Miss: st = "MISS"; break;
            }
            std::ostringstream cands;
            for (size_t i = 0; i < std::min<size_t>(3, r->candidates.size()); ++i) {
                if (i > 0) cands << " | ";
                cands << r->candidates[i].offset_hex << "(" << std::fixed << std::setprecision(2)
                      << r->candidates[i].score << ")";
            }
            std::string detail = r->reason;
            if (!cands.str().empty() && r->source != "NAME") {
                detail += "  [" + cands.str() + "]";
            }

            out << std::left << std::setw(34) << r->key
                << std::right << std::setw(10) << r->old_offset
                << std::setw(10) << (r->new_offset.empty() ? "--" : r->new_offset)
                << std::setw(7) << std::fixed << std::setprecision(2) << r->confidence << "  "
                << std::left << std::setw(7) << r->source
                << st << "  " << detail << "\n";
        }
        out << "\n";
    } else {
        if (s.changed > 0) {
            out << std::string(74, '-') << "\n";
            out << "CHANGED OFFSETS (need update):\n";
            out << std::string(74, '-') << "\n";
            for (const auto& r : m_results) {
                if (r.analyze_status != AnalyzeStatus::Changed) continue;
                out << "  " << r.key << "\n";
                out << "    Old: " << r.old_offset << "\n";
                out << "    New: " << r.new_offset << "\n";
                if (!r.obf_name.empty()) out << "    Obf: " << r.obf_name << "\n";
                if (!r.resolved_class.empty()) out << "    Class: " << r.resolved_class << "\n";
                out << "\n";
            }
        }
    }

    if (!m_warnings.empty()) {
        out << std::string(74, '-') << "\n";
        out << "WARNINGS (" << m_warnings.size() << "):\n";
        out << std::string(74, '-') << "\n";
        for (const auto& w : m_warnings) {
            out << "  " << w << "\n";
        }
        out << "\n";
    }

    return out.str();
}

namespace {

bool write_text_file(const std::string& path, const std::string& content, std::string* out_error) {
    std::ofstream f(to_fs_path(path), std::ios::binary);
    if (!f.is_open()) {
        if (out_error) *out_error = "Failed to open file for writing: " + path;
        return false;
    }
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!f.good()) {
        if (out_error) *out_error = "Failed while writing file: " + path;
        return false;
    }
    return true;
}

} // namespace

bool OffsetUpdater::write_offsets_h(const std::string& output_path, bool hybrid_mode, std::string* out_error) const {
    return write_text_file(output_path, generate_offsets_h_text(hybrid_mode), out_error);
}

bool OffsetUpdater::write_bones_h(const std::string& output_path, bool hybrid_mode, std::string* out_error) const {
    return write_text_file(output_path, generate_bones_h_text(hybrid_mode), out_error);
}

bool OffsetUpdater::write_report(const std::string& output_path, bool hybrid_mode, std::string* out_error) const {
    return write_text_file(output_path, generate_report_text(hybrid_mode), out_error);
}

} // namespace bluedump::core
