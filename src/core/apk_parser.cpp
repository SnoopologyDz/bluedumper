#include "apk_parser.hpp"
#include "adb_manager.hpp"
#include "memory_dumper.hpp"
#include "../../vendor/miniz/miniz.h"
#include "../../vendor/json/json.hpp"

#include <fstream>
#include <iomanip>
#include <iostream>
#include <cstring>
#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <memory>
#include <sstream>
#include <unordered_set>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace bluedump::core {

namespace {

constexpr uint16_t RES_STRING_POOL_TYPE       = 0x0001;
constexpr uint16_t RES_TABLE_TYPE             = 0x0002;
constexpr uint16_t RES_XML_TYPE               = 0x0003;
constexpr uint16_t RES_XML_START_ELEMENT_TYPE = 0x0102;
constexpr uint16_t RES_XML_RESOURCE_MAP_TYPE  = 0x0180;
constexpr uint16_t RES_TABLE_PACKAGE_TYPE     = 0x0200;
constexpr uint16_t RES_TABLE_TYPE_TYPE        = 0x0201;

constexpr uint8_t  VAL_TYPE_REFERENCE         = 0x01;
constexpr uint8_t  VAL_TYPE_ATTRIBUTE         = 0x02;
constexpr uint8_t  VAL_TYPE_STRING            = 0x03;

constexpr uint32_t ATTR_LABEL                 = 0x01010001;
constexpr uint32_t ATTR_ICON                  = 0x01010002;
constexpr uint32_t ATTR_VERSION_CODE          = 0x0101021B;
constexpr uint32_t ATTR_VERSION_NAME          = 0x0101021C;
constexpr uint32_t ATTR_ROUND_ICON            = 0x0101052C;

constexpr uint8_t  TYPE_FLAG_SPARSE           = 0x01;
constexpr uint8_t  TYPE_FLAG_OFFSET16         = 0x02;

inline uint16_t read_u16(const uint8_t* ptr) {
    return static_cast<uint16_t>(ptr[0]) | (static_cast<uint16_t>(ptr[1]) << 8);
}

inline uint32_t read_u32(const uint8_t* ptr) {
    return static_cast<uint32_t>(ptr[0]) |
           (static_cast<uint32_t>(ptr[1]) << 8) |
           (static_cast<uint32_t>(ptr[2]) << 16) |
           (static_cast<uint32_t>(ptr[3]) << 24);
}

inline uint64_t read_u64(const uint8_t* ptr) {
    uint64_t val = 0;
    for (int i = 0; i < 8; ++i) {
        val |= (static_cast<uint64_t>(ptr[i]) << (i * 8));
    }
    return val;
}

std::string to_lower_str(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string quote_sh(const std::string& path) {
    std::string out = "'";
    for (char c : path) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

std::string current_timestamp_str() {
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &now);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_now);
    return std::string(buf);
}

// Bounds-checked Android ResStringPool reader
std::vector<std::string> parse_string_pool(const uint8_t* data, size_t data_size, size_t chunk_offset) {
    std::vector<std::string> out;
    if (chunk_offset + 28 > data_size) return out;

    uint16_t chunk_type = read_u16(data + chunk_offset);
    uint16_t hdr_size = read_u16(data + chunk_offset + 2);
    uint32_t chunk_size = read_u32(data + chunk_offset + 4);
    if (chunk_type != RES_STRING_POOL_TYPE || chunk_size < 28) return out;

    size_t chunk_end = (std::min)(data_size, chunk_offset + static_cast<size_t>(chunk_size));
    uint32_t string_count = read_u32(data + chunk_offset + 8);
    uint32_t flags = read_u32(data + chunk_offset + 16);
    uint32_t strings_start = read_u32(data + chunk_offset + 20);
    bool is_utf8 = (flags & (1U << 8)) != 0;

    if (chunk_offset + hdr_size > chunk_end) return out;
    size_t max_offsets = (chunk_end - (chunk_offset + hdr_size)) / 4;
    if (string_count > max_offsets) string_count = static_cast<uint32_t>(max_offsets);

    size_t str_base = chunk_offset + strings_start;
    if (str_base > chunk_end) return out;

    out.reserve(string_count);
    const uint8_t* off_ptr = data + chunk_offset + hdr_size;

    for (uint32_t i = 0; i < string_count; ++i) {
        uint32_t rel_off = read_u32(off_ptr + i * 4);
        size_t pos = str_base + rel_off;
        if (pos >= chunk_end) {
            out.emplace_back("");
            continue;
        }

        if (is_utf8) {
            if (pos + 2 > chunk_end) { out.emplace_back(""); continue; }
            uint16_t char_len = data[pos++];
            if (char_len & 0x80) {
                if (pos >= chunk_end) { out.emplace_back(""); continue; }
                char_len = static_cast<uint16_t>(((char_len & 0x7F) << 8) | data[pos++]);
            }
            if (pos >= chunk_end) { out.emplace_back(""); continue; }
            uint16_t byte_len = data[pos++];
            if (byte_len & 0x80) {
                if (pos >= chunk_end) { out.emplace_back(""); continue; }
                byte_len = static_cast<uint16_t>(((byte_len & 0x7F) << 8) | data[pos++]);
            }
            size_t avail = chunk_end - pos;
            size_t take = (std::min<size_t>)(byte_len, avail);
            out.emplace_back(reinterpret_cast<const char*>(data + pos), take);
        } else {
            if (pos + 2 > chunk_end) { out.emplace_back(""); continue; }
            uint32_t len = read_u16(data + pos);
            pos += 2;
            if (len & 0x8000) {
                if (pos + 2 > chunk_end) { out.emplace_back(""); continue; }
                uint16_t second = read_u16(data + pos);
                pos += 2;
                len = ((len & 0x7FFF) << 16) | second;
            }
            size_t max_chars = (chunk_end - pos) / 2;
            size_t take = (std::min<size_t>)(len, max_chars);
            std::wstring wstr(take, L'\0');
            for (size_t c = 0; c < take; ++c) {
                wstr[c] = static_cast<wchar_t>(read_u16(data + pos + c * 2));
            }
            out.push_back(AdbProcess::to_utf8(wstr));
        }
    }

    return out;
}

struct ArscValue {
    uint8_t data_type = 0;
    uint32_t data = 0;
    bool valid = false;
};

struct ArscConfig {
    uint16_t density = 0;
    bool is_default = false;
    bool has_locale = false;
};

struct ArscCandidate {
    ArscConfig config;
    ArscValue value;
    std::vector<ArscValue> bag_values;
};

class ArscTable {
public:
    explicit ArscTable(const std::vector<uint8_t>& arsc) : m_data(arsc) {
        parse();
    }

    std::string best_string(uint32_t res_id, int depth = 0) const {
        if (depth > 4 || res_id == 0) return "";
        auto cands = find_candidates(res_id);
        if (cands.empty()) return "";

        std::sort(cands.begin(), cands.end(), [](const ArscCandidate& a, const ArscCandidate& b) {
            if (a.config.is_default != b.config.is_default) return a.config.is_default > b.config.is_default;
            if (a.config.has_locale != b.config.has_locale) return a.config.has_locale < b.config.has_locale;
            return false;
        });

        for (const auto& c : cands) {
            if (c.value.valid && c.value.data_type == VAL_TYPE_STRING) {
                if (c.value.data < m_strings.size() && !m_strings[c.value.data].empty()) {
                    return m_strings[c.value.data];
                }
            }
            if (c.value.valid && (c.value.data_type == VAL_TYPE_REFERENCE || c.value.data_type == VAL_TYPE_ATTRIBUTE)) {
                if (c.value.data != 0 && c.value.data != res_id) {
                    std::string nested = best_string(c.value.data, depth + 1);
                    if (!nested.empty()) return nested;
                }
            }
        }
        return "";
    }

    std::vector<std::string> drawable_paths(uint32_t res_id, int depth = 0) const {
        std::vector<std::string> result;
        if (depth > 4 || res_id == 0) return result;

        struct RankedPath {
            int score;
            std::string path;
        };
        std::vector<RankedPath> ranked;

        auto score_path = [](const ArscConfig& cfg, const std::string& p) -> int {
            int s = 0;
            switch (cfg.density) {
                case 0xFFFE: s = 100; break; // DENSITY_ANY
                case 0xFFFF: s = 90; break;  // DENSITY_NONE
                case 480:    s = 100; break; // xxhdpi
                case 320:    s = 99; break;  // xhdpi
                case 640:    s = 95; break;  // xxxhdpi
                case 240:    s = 92; break;  // hdpi
                case 160:    s = 85; break;  // mdpi
                case 120:    s = 70; break;  // ldpi
                case 0:      s = 60; break;
                default:     s = 50; break;
            }
            std::string low = to_lower_str(p);
            if (low.ends_with(".png") || low.ends_with(".jpg") || low.ends_with(".jpeg")) {
                s += 30; // Prefer raster formats natively supported by stb_image
            } else if (low.ends_with(".webp")) {
                s += 20;
            } else if (low.ends_with(".xml")) {
                s -= 20;
            }
            return s;
        };

        auto cands = find_candidates(res_id);
        for (const auto& c : cands) {
            if (c.value.valid && c.value.data_type == VAL_TYPE_STRING && c.value.data < m_strings.size()) {
                const std::string& text = m_strings[c.value.data];
                if (!text.empty() && text.find('/') != std::string::npos) {
                    ranked.push_back({ score_path(c.config, text), text });
                    continue;
                }
            }
            if (c.value.valid && (c.value.data_type == VAL_TYPE_REFERENCE || c.value.data_type == VAL_TYPE_ATTRIBUTE)) {
                if (c.value.data != 0 && c.value.data != res_id) {
                    for (const auto& nested : drawable_paths(c.value.data, depth + 1)) {
                        ranked.push_back({ score_path(c.config, nested) - 1, nested });
                    }
                }
            }
            for (const auto& bv : c.bag_values) {
                if (bv.valid && (bv.data_type == VAL_TYPE_REFERENCE || bv.data_type == VAL_TYPE_ATTRIBUTE)) {
                    if (bv.data != 0 && bv.data != res_id) {
                        for (const auto& nested : drawable_paths(bv.data, depth + 1)) {
                            ranked.push_back({ score_path(c.config, nested) - 2, nested });
                        }
                    }
                }
            }
        }

        std::sort(ranked.begin(), ranked.end(), [](const RankedPath& a, const RankedPath& b) {
            return a.score > b.score;
        });

        std::unordered_set<std::string> seen;
        for (const auto& item : ranked) {
            if (seen.insert(item.path).second) {
                result.push_back(item.path);
            }
        }
        return result;
    }

private:
    struct TypeChunk {
        uint8_t type_id = 0;
        ArscConfig config;
        std::unordered_map<uint16_t, size_t> entries;
    };

    struct PackageData {
        uint32_t id = 0;
        std::vector<TypeChunk> chunks;
    };

    void parse() {
        if (m_data.size() < 12) return;
        uint16_t table_type = read_u16(m_data.data());
        uint16_t hdr_size = read_u16(m_data.data() + 2);
        uint32_t table_size = read_u32(m_data.data() + 4);
        if (table_type != RES_TABLE_TYPE) return;

        size_t cursor = hdr_size;
        size_t end = (std::min<size_t>)(table_size, m_data.size());

        while (cursor + 8 <= end) {
            uint16_t chunk_type = read_u16(m_data.data() + cursor);
            uint16_t chunk_hdr = read_u16(m_data.data() + cursor + 2);
            uint32_t chunk_size = read_u32(m_data.data() + cursor + 4);
            if (chunk_size < 8) break;

            if (chunk_type == RES_STRING_POOL_TYPE) {
                m_strings = parse_string_pool(m_data.data(), end, cursor);
            } else if (chunk_type == RES_TABLE_PACKAGE_TYPE) {
                parse_package(cursor, chunk_hdr, (std::min<size_t>)(cursor + chunk_size, end));
            }
            cursor += chunk_size;
        }
    }

    void parse_package(size_t offset, uint16_t hdr_size, size_t pkg_end) {
        if (offset + 12 > pkg_end) return;
        uint32_t pkg_id = read_u32(m_data.data() + offset + 8);
        PackageData pkg;
        pkg.id = pkg_id;

        size_t cursor = offset + hdr_size;
        while (cursor + 8 <= pkg_end) {
            uint16_t chunk_type = read_u16(m_data.data() + cursor);
            uint16_t inner_hdr = read_u16(m_data.data() + cursor + 2);
            uint32_t inner_size = read_u32(m_data.data() + cursor + 4);
            if (inner_size < 8) break;

            size_t inner_end = (std::min<size_t>)(cursor + inner_size, pkg_end);
            if (chunk_type == RES_TABLE_TYPE_TYPE) {
                parse_type(pkg, cursor, inner_hdr, inner_end);
            }
            cursor += inner_size;
        }

        m_packages[pkg_id] = std::move(pkg);
    }

    void parse_type(PackageData& pkg, size_t offset, uint16_t hdr_size, size_t chunk_end) {
        if (offset + 24 > chunk_end || offset + hdr_size > chunk_end) return;
        uint8_t type_id = m_data[offset + 8];
        uint8_t flags = m_data[offset + 9];
        uint32_t entry_count = read_u32(m_data.data() + offset + 12);
        uint32_t entries_start = read_u32(m_data.data() + offset + 16);
        uint32_t config_size = read_u32(m_data.data() + offset + 20);

        ArscConfig cfg;
        if (config_size >= 16 && offset + 20 + 16 <= chunk_end) {
            const uint8_t* raw = m_data.data() + offset + 20;
            bool has_lang = (raw[8] != 0 || raw[9] != 0);
            bool has_country = (raw[10] != 0 || raw[11] != 0);
            cfg.has_locale = has_lang || has_country;
            cfg.density = read_u16(raw + 14);
            cfg.is_default = !cfg.has_locale && (cfg.density == 0 || cfg.density == 0xFFFE);
        }

        TypeChunk tc;
        tc.type_id = type_id;
        tc.config = cfg;

        size_t base = offset + entries_start;
        size_t index = offset + hdr_size;
        if (base > chunk_end || index > chunk_end) return;

        if (flags & TYPE_FLAG_SPARSE) {
            size_t max_items = (chunk_end - index) / 4;
            uint32_t count = (std::min<uint32_t>)(entry_count, static_cast<uint32_t>(max_items));
            for (uint32_t i = 0; i < count; ++i) {
                uint16_t entry_id = read_u16(m_data.data() + index + i * 4);
                uint16_t entry_off = read_u16(m_data.data() + index + i * 4 + 2);
                tc.entries[entry_id] = base + static_cast<size_t>(entry_off) * 4;
            }
        } else if (flags & TYPE_FLAG_OFFSET16) {
            size_t max_items = (chunk_end - index) / 2;
            uint32_t count = (std::min<uint32_t>)(entry_count, static_cast<uint32_t>(max_items));
            for (uint32_t i = 0; i < count; ++i) {
                uint16_t val = read_u16(m_data.data() + index + i * 2);
                if (val != 0xFFFF) {
                    tc.entries[static_cast<uint16_t>(i)] = base + static_cast<size_t>(val) * 4;
                }
            }
        } else {
            size_t max_items = (chunk_end - index) / 4;
            uint32_t count = (std::min<uint32_t>)(entry_count, static_cast<uint32_t>(max_items));
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t val = read_u32(m_data.data() + index + i * 4);
                if (val != 0xFFFFFFFF) {
                    tc.entries[static_cast<uint16_t>(i)] = base + static_cast<size_t>(val);
                }
            }
        }

        pkg.chunks.push_back(std::move(tc));
    }

    std::vector<ArscCandidate> find_candidates(uint32_t res_id) const {
        std::vector<ArscCandidate> found;
        uint32_t pkg_id = (res_id >> 24) & 0xFF;
        uint8_t type_id = static_cast<uint8_t>((res_id >> 16) & 0xFF);
        uint16_t entry_id = static_cast<uint16_t>(res_id & 0xFFFF);

        const PackageData* pkg = nullptr;
        auto it = m_packages.find(pkg_id);
        if (it != m_packages.end()) {
            pkg = &it->second;
        } else if (!m_packages.empty()) {
            pkg = &m_packages.begin()->second;
        }
        if (!pkg) return found;

        for (const auto& chunk : pkg->chunks) {
            if (chunk.type_id != type_id) continue;
            auto eit = chunk.entries.find(entry_id);
            if (eit == chunk.entries.end()) continue;

            size_t entry_off = eit->second;
            if (entry_off + 8 > m_data.size()) continue;

            uint16_t entry_flags = read_u16(m_data.data() + entry_off + 2);
            size_t cursor = entry_off + 8;

            ArscCandidate cand;
            cand.config = chunk.config;

            if (entry_flags & 0x0001) { // complex/bag
                if (cursor + 8 > m_data.size()) continue;
                uint32_t count = read_u32(m_data.data() + cursor + 4);
                cursor += 8;
                size_t max_bag = (m_data.size() - cursor) / 12;
                count = (std::min<uint32_t>)(count, static_cast<uint32_t>(max_bag));
                for (uint32_t b = 0; b < count; ++b) {
                    ArscValue av;
                    av.data_type = m_data[cursor + 7];
                    av.data = read_u32(m_data.data() + cursor + 8);
                    av.valid = true;
                    cand.bag_values.push_back(av);
                    cursor += 12;
                }
                if (!cand.bag_values.empty()) found.push_back(std::move(cand));
            } else {
                if (cursor + 8 > m_data.size()) continue;
                cand.value.data_type = m_data[cursor + 3];
                cand.value.data = read_u32(m_data.data() + cursor + 4);
                cand.value.valid = true;
                found.push_back(std::move(cand));
            }
        }

        return found;
    }

    const std::vector<uint8_t>& m_data;
    std::vector<std::string> m_strings;
    std::unordered_map<uint32_t, PackageData> m_packages;
};

// Extract all TYPE_REFERENCE / TYPE_ATTRIBUTE resource IDs from an adaptive icon / vector binary XML
std::vector<uint32_t> extract_axml_references(const std::vector<uint8_t>& data) {
    std::vector<uint32_t> refs;
    if (data.size() < 8) return refs;
    uint16_t root_type = read_u16(data.data());
    uint16_t root_hdr = read_u16(data.data() + 2);
    uint32_t root_size = read_u32(data.data() + 4);
    if (root_type != RES_XML_TYPE) return refs;

    size_t cursor = root_hdr;
    size_t end = (std::min<size_t>)(root_size, data.size());

    while (cursor + 8 <= end) {
        uint16_t chunk_type = read_u16(data.data() + cursor);
        uint16_t hdr_size = read_u16(data.data() + cursor + 2);
        uint32_t chunk_size = read_u32(data.data() + cursor + 4);
        if (chunk_size < 8) break;

        if (chunk_type == RES_XML_START_ELEMENT_TYPE && cursor + hdr_size + 14 <= end) {
            const uint8_t* elem = data.data() + cursor + hdr_size;
            uint16_t attr_start = read_u16(elem + 8);
            uint16_t attr_size = read_u16(elem + 10);
            uint16_t attr_count = read_u16(elem + 12);
            if (attr_size >= 20) {
                const uint8_t* attr_ptr = elem + attr_start;
                for (uint16_t a = 0; a < attr_count; ++a) {
                    if (attr_ptr + 20 > data.data() + end) break;
                    uint8_t dtype = attr_ptr[15];
                    uint32_t dval = read_u32(attr_ptr + 16);
                    if ((dtype == VAL_TYPE_REFERENCE || dtype == VAL_TYPE_ATTRIBUTE) && dval != 0) {
                        refs.push_back(dval);
                    }
                    attr_ptr += attr_size;
                }
            }
        }
        cursor += chunk_size;
    }
    return refs;
}

std::function<std::vector<uint8_t>(uint64_t, uint64_t)> make_remote_reader(
    const std::string& remote_apk_path,
    uint64_t total_size
) {
    std::string quoted = quote_sh(remote_apk_path);
    // APKs live under /data/app, which the shell user cannot traverse. Probe as
    // shell first (fast path for readable locations) and switch to su once.
    auto use_root = std::make_shared<bool>(false);

    auto read_range = [quoted](uint64_t offset, uint64_t length, bool root) -> std::vector<uint8_t> {
        const uint64_t block_size = 65536;
        uint64_t skip = offset / block_size;
        uint64_t within = offset % block_size;
        uint64_t blocks = (within + length + block_size - 1) / block_size;

        std::string cmd = "dd if=" + quoted + " bs=" + std::to_string(block_size) +
                          " skip=" + std::to_string(skip) + " count=" + std::to_string(blocks) + " 2>/dev/null";
        std::vector<uint8_t> raw = root ? AdbManager::instance().exec_out_root(cmd, 90000)
                                        : AdbManager::instance().exec_out(cmd, 90000);
        if (raw.size() >= within + length) {
            return std::vector<uint8_t>(raw.begin() + static_cast<ptrdiff_t>(within),
                                        raw.begin() + static_cast<ptrdiff_t>(within + length));
        }

        // Fallback for older Android builds where toybox dd behaves unexpectedly
        std::string fb_cmd = "tail -c +" + std::to_string(offset + 1) + " " + quoted +
                             " | head -c " + std::to_string(length);
        std::vector<uint8_t> fb_raw = root ? AdbManager::instance().exec_out_root(fb_cmd, 90000)
                                           : AdbManager::instance().exec_out(fb_cmd, 90000);
        if (fb_raw.size() >= length) {
            fb_raw.resize(static_cast<size_t>(length));
            return fb_raw;
        }
        return {};
    };

    return [read_range, total_size, use_root](uint64_t offset, uint64_t length) -> std::vector<uint8_t> {
        if (length == 0 || offset >= total_size) return {};
        length = (std::min<uint64_t>)(length, total_size - offset);

        std::vector<uint8_t> out = read_range(offset, length, *use_root);
        if (out.empty() && !*use_root) {
            out = read_range(offset, length, true);
            if (!out.empty()) *use_root = true;
        }
        return out;
    };
}

std::function<std::vector<uint8_t>(uint64_t, uint64_t)> make_local_reader(
    std::ifstream& file,
    uint64_t total_size
) {
    return [&file, total_size](uint64_t offset, uint64_t length) -> std::vector<uint8_t> {
        if (length == 0 || offset >= total_size) return {};
        length = (std::min<uint64_t>)(length, total_size - offset);
        std::vector<uint8_t> buf(static_cast<size_t>(length));
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(length));
        size_t got = static_cast<size_t>(file.gcount());
        buf.resize(got);
        return buf;
    };
}

struct InflateStreamGuard {
    mz_stream stream{};
    bool active = false;
    bool init() {
        active = (mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS) == MZ_OK);
        return active;
    }
    ~InflateStreamGuard() {
        if (active) mz_inflateEnd(&stream);
    }
};

} // namespace

ApkParser::ApkParser() {}

std::string ApkParser::sniff_image_format(const std::vector<uint8_t>& bytes) {
    if (bytes.size() >= 8 &&
        bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G' &&
        bytes[4] == 0x0D && bytes[5] == 0x0A && bytes[6] == 0x1A && bytes[7] == 0x0A) {
        return "png";
    }
    if (bytes.size() >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF) {
        return "jpg";
    }
    if (bytes.size() >= 12 &&
        bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F' &&
        bytes[8] == 'W' && bytes[9] == 'E' && bytes[10] == 'B' && bytes[11] == 'P') {
        return "webp";
    }
    if (bytes.size() >= 4 &&
        bytes[0] == 'G' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == '8') {
        return "gif";
    }
    return "";
}

bool ApkParser::decompress_deflate(const uint8_t* compressed_data,
                                   size_t compressed_size,
                                   uint8_t* output_data,
                                   size_t output_size) {
    InflateStreamGuard guard;
    if (!guard.init()) return false;

    guard.stream.next_in = compressed_data;
    guard.stream.avail_in = static_cast<mz_uint32>(compressed_size);
    guard.stream.next_out = output_data;
    guard.stream.avail_out = static_cast<mz_uint32>(output_size);

    int status = mz_inflate(&guard.stream, MZ_FINISH);
    return (status == MZ_STREAM_END || status == MZ_OK);
}

bool ApkParser::parse_central_directory(
    const RangeReader& reader,
    uint64_t total_size,
    std::unordered_map<std::string, RemoteZipEntry>& out_entries
) {
    if (total_size < 22) return false;

    uint64_t tail_len = (std::min<uint64_t>)(total_size, 65536 + 1024);
    uint64_t tail_start = total_size - tail_len;
    std::vector<uint8_t> tail = reader(tail_start, tail_len);
    if (tail.size() < 22) return false;

    // Search backwards for EOCD signature 0x06054b50 ("PK\x05\x06")
    int64_t eocd_pos = -1;
    int64_t fallback_eocd_pos = -1;
    for (int64_t i = static_cast<int64_t>(tail.size()) - 22; i >= 0; --i) {
        if (tail[i] == 'P' && tail[i + 1] == 'K' && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            uint16_t comment_len = read_u16(tail.data() + i + 20);
            if (static_cast<size_t>(i + 22 + comment_len) == tail.size()) {
                eocd_pos = i;
                break;
            }
            if (fallback_eocd_pos < 0) fallback_eocd_pos = i;
        }
    }
    if (eocd_pos < 0) eocd_pos = fallback_eocd_pos;
    if (eocd_pos < 0) return false;

    const uint8_t* eocd_ptr = tail.data() + eocd_pos;
    uint64_t cd_size = read_u32(eocd_ptr + 12);
    uint64_t cd_offset = read_u32(eocd_ptr + 16);
    uint64_t num_entries = read_u16(eocd_ptr + 10);

    // Check for ZIP64 locator immediately preceding EOCD
    if ((cd_size == 0xFFFFFFFF || cd_offset == 0xFFFFFFFF || num_entries == 0xFFFF) && eocd_pos >= 20) {
        for (int64_t i = eocd_pos - 20; i >= 0 && i >= eocd_pos - 64; --i) {
            if (tail[i] == 'P' && tail[i + 1] == 'K' && tail[i + 2] == 0x06 && tail[i + 3] == 0x07) {
                uint64_t zip64_eocd_offset = read_u64(tail.data() + i + 8);
                std::vector<uint8_t> z64 = reader(zip64_eocd_offset, 56);
                if (z64.size() >= 56 &&
                    z64[0] == 'P' && z64[1] == 'K' && z64[2] == 0x06 && z64[3] == 0x06) {
                    num_entries = read_u64(z64.data() + 32);
                    cd_size = read_u64(z64.data() + 40);
                    cd_offset = read_u64(z64.data() + 48);
                }
                break;
            }
        }
    }

    if (cd_size == 0 || cd_offset >= total_size || cd_size > total_size - cd_offset) {
        return false;
    }

    std::vector<uint8_t> cd = reader(cd_offset, cd_size);
    if (cd.size() < cd_size) return false;

    size_t cursor = 0;
    while (cursor + 46 <= cd.size()) {
        if (cd[cursor] != 'P' || cd[cursor + 1] != 'K' || cd[cursor + 2] != 0x01 || cd[cursor + 3] != 0x02) {
            break;
        }

        uint16_t method = read_u16(cd.data() + cursor + 10);
        uint32_t crc = read_u32(cd.data() + cursor + 16);
        uint64_t csize = read_u32(cd.data() + cursor + 20);
        uint64_t usize = read_u32(cd.data() + cursor + 24);
        uint16_t name_len = read_u16(cd.data() + cursor + 28);
        uint16_t extra_len = read_u16(cd.data() + cursor + 30);
        uint16_t comment_len = read_u16(cd.data() + cursor + 32);
        uint64_t local_hdr_offset = read_u32(cd.data() + cursor + 42);

        if (cursor + 46 + name_len > cd.size()) break;

        std::string filename(reinterpret_cast<const char*>(cd.data() + cursor + 46), name_len);

        if (csize == 0xFFFFFFFF || usize == 0xFFFFFFFF || local_hdr_offset == 0xFFFFFFFF) {
            size_t extra_pos = cursor + 46 + name_len;
            size_t extra_end = (std::min)(extra_pos + extra_len, cd.size());
            while (extra_pos + 4 <= extra_end) {
                uint16_t tag = read_u16(cd.data() + extra_pos);
                uint16_t len = read_u16(cd.data() + extra_pos + 2);
                if (tag == 0x0001) {
                    size_t body = extra_pos + 4;
                    size_t body_end = (std::min)(body + len, extra_end);
                    if (usize == 0xFFFFFFFF && body + 8 <= body_end) {
                        usize = read_u64(cd.data() + body);
                        body += 8;
                    }
                    if (csize == 0xFFFFFFFF && body + 8 <= body_end) {
                        csize = read_u64(cd.data() + body);
                        body += 8;
                    }
                    if (local_hdr_offset == 0xFFFFFFFF && body + 8 <= body_end) {
                        local_hdr_offset = read_u64(cd.data() + body);
                        body += 8;
                    }
                    break;
                }
                extra_pos += 4 + len;
            }
        }

        RemoteZipEntry entry;
        entry.filename = filename;
        entry.compression_method = method;
        entry.crc32 = crc;
        entry.compressed_size = csize;
        entry.uncompressed_size = usize;
        entry.local_header_offset = local_hdr_offset;

        out_entries[filename] = std::move(entry);
        cursor += 46 + name_len + extra_len + comment_len;
    }

    return !out_entries.empty();
}

std::vector<uint8_t> ApkParser::read_entry_data(
    const RangeReader& reader,
    const RemoteZipEntry& entry
) {
    if (entry.uncompressed_size == 0 && entry.compressed_size == 0) return {};

    std::vector<uint8_t> local_hdr = reader(entry.local_header_offset, 30);
    if (local_hdr.size() < 30) return {};
    if (local_hdr[0] != 'P' || local_hdr[1] != 'K' || local_hdr[2] != 0x03 || local_hdr[3] != 0x04) {
        return {};
    }

    uint16_t name_len = read_u16(local_hdr.data() + 26);
    uint16_t extra_len = read_u16(local_hdr.data() + 28);
    uint64_t data_offset = entry.local_header_offset + 30 + name_len + extra_len;

    std::vector<uint8_t> comp_bytes = reader(data_offset, entry.compressed_size);
    if (comp_bytes.size() < entry.compressed_size) return {};

    if (entry.compression_method == 0) {
        return comp_bytes;
    } else if (entry.compression_method == 8) {
        std::vector<uint8_t> uncompressed(static_cast<size_t>(entry.uncompressed_size));
        if (decompress_deflate(comp_bytes.data(), comp_bytes.size(), uncompressed.data(), uncompressed.size())) {
            return uncompressed;
        }
    }

    return {};
}

bool ApkParser::stream_entry_to_file(
    const RangeReader& reader,
    const RemoteZipEntry& entry,
    const std::string& dest_path,
    const std::function<void(uint64_t written, uint64_t total)>& on_chunk
) {
    std::vector<uint8_t> local_hdr = reader(entry.local_header_offset, 30);
    if (local_hdr.size() < 30) return false;
    if (local_hdr[0] != 'P' || local_hdr[1] != 'K' || local_hdr[2] != 0x03 || local_hdr[3] != 0x04) {
        return false;
    }

    uint16_t name_len = read_u16(local_hdr.data() + 26);
    uint16_t extra_len = read_u16(local_hdr.data() + 28);
    uint64_t data_offset = entry.local_header_offset + 30 + name_len + extra_len;

    std::ofstream out(dest_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    if (entry.compressed_size == 0) {
        return entry.uncompressed_size == 0;
    }

    constexpr uint64_t CHUNK_SIZE = 2ULL * 1024 * 1024; // 2 MB chunks

    if (entry.compression_method == 0) {
        uint64_t pos = 0;
        while (pos < entry.compressed_size) {
            uint64_t step = (std::min<uint64_t>)(CHUNK_SIZE, entry.compressed_size - pos);
            std::vector<uint8_t> chunk = reader(data_offset + pos, step);
            if (chunk.size() < step) return false;
            out.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
            if (!out.good()) return false;
            pos += chunk.size();
            if (on_chunk) on_chunk(pos, entry.uncompressed_size);
        }
        return true;
    }

    if (entry.compression_method != 8) {
        return false;
    }

    InflateStreamGuard guard;
    if (!guard.init()) return false;

    std::vector<uint8_t> out_buf(static_cast<size_t>(CHUNK_SIZE));
    uint64_t comp_pos = 0;
    uint64_t written = 0;

    while (comp_pos < entry.compressed_size) {
        uint64_t step = (std::min<uint64_t>)(CHUNK_SIZE, entry.compressed_size - comp_pos);
        std::vector<uint8_t> in_chunk = reader(data_offset + comp_pos, step);
        if (in_chunk.size() < step) return false;
        comp_pos += in_chunk.size();

        guard.stream.next_in = in_chunk.data();
        guard.stream.avail_in = static_cast<mz_uint32>(in_chunk.size());

        int flush = (comp_pos >= entry.compressed_size) ? MZ_FINISH : MZ_NO_FLUSH;
        while (true) {
            guard.stream.next_out = out_buf.data();
            guard.stream.avail_out = static_cast<mz_uint32>(out_buf.size());

            int status = mz_inflate(&guard.stream, flush);
            size_t produced = out_buf.size() - guard.stream.avail_out;
            if (produced > 0) {
                out.write(reinterpret_cast<const char*>(out_buf.data()), static_cast<std::streamsize>(produced));
                if (!out.good()) return false;
                written += produced;
            }

            if (status == MZ_STREAM_END) {
                break;
            }
            if (status != MZ_OK && status != MZ_BUF_ERROR) {
                return false;
            }
            if (guard.stream.avail_out > 0 && guard.stream.avail_in == 0) {
                break;
            }
        }

        if (on_chunk) on_chunk(written, entry.uncompressed_size);
    }

    return out.good();
}

void ApkParser::parse_manifest(
    const std::vector<uint8_t>& data,
    ApkDetails& details,
    uint32_t& icon_res_id,
    uint32_t& label_res_id
) {
    icon_res_id = 0;
    label_res_id = 0;
    if (data.size() < 8) return;

    uint16_t root_type = read_u16(data.data());
    uint16_t root_hdr_size = read_u16(data.data() + 2);
    uint32_t root_size = read_u32(data.data() + 4);
    if (root_type != RES_XML_TYPE) return;

    std::vector<std::string> string_pool;
    std::vector<uint32_t> res_ids;
    uint32_t round_icon_res_id = 0;

    size_t cursor = root_hdr_size;
    size_t end = (std::min<size_t>)(root_size, data.size());

    while (cursor + 8 <= end) {
        uint16_t chunk_type = read_u16(data.data() + cursor);
        uint16_t hdr_size = read_u16(data.data() + cursor + 2);
        uint32_t chunk_size = read_u32(data.data() + cursor + 4);
        if (chunk_size < 8) break;

        if (chunk_type == RES_STRING_POOL_TYPE) {
            string_pool = parse_string_pool(data.data(), end, cursor);
        } else if (chunk_type == RES_XML_RESOURCE_MAP_TYPE) {
            if (chunk_size >= hdr_size && cursor + chunk_size <= end) {
                size_t count = (chunk_size - hdr_size) / 4;
                const uint8_t* ptr = data.data() + cursor + hdr_size;
                res_ids.resize(count);
                for (size_t i = 0; i < count; ++i) {
                    res_ids[i] = read_u32(ptr + i * 4);
                }
            }
        } else if (chunk_type == RES_XML_START_ELEMENT_TYPE) {
            if (cursor + hdr_size + 14 <= end) {
                const uint8_t* elem = data.data() + cursor + hdr_size;
                uint32_t name_idx = read_u32(elem + 4);
                uint16_t attr_start = read_u16(elem + 8);
                uint16_t attr_size = read_u16(elem + 10);
                uint16_t attr_count = read_u16(elem + 12);

                std::string tag_name = (name_idx < string_pool.size()) ? string_pool[name_idx] : "";

                if (attr_size >= 20) {
                    const uint8_t* attr_ptr = elem + attr_start;
                    for (uint16_t a = 0; a < attr_count; ++a) {
                        if (attr_ptr + 20 > data.data() + end) break;
                        uint32_t a_name_idx = read_u32(attr_ptr + 4);
                        uint32_t raw_val_idx = read_u32(attr_ptr + 8);
                        uint8_t data_type = attr_ptr[15];
                        uint32_t data_val = read_u32(attr_ptr + 16);

                        std::string attr_name = (a_name_idx < string_pool.size()) ? string_pool[a_name_idx] : "";
                        uint32_t attr_res_id = (a_name_idx < res_ids.size()) ? res_ids[a_name_idx] : 0;

                        auto get_string_val = [&]() -> std::string {
                            if (raw_val_idx != 0xFFFFFFFF && raw_val_idx < string_pool.size()) {
                                return string_pool[raw_val_idx];
                            }
                            if (data_type == VAL_TYPE_STRING && data_val < string_pool.size()) {
                                return string_pool[data_val];
                            }
                            return "";
                        };

                        if (tag_name == "manifest") {
                            if (attr_name == "package") {
                                std::string v = get_string_val();
                                if (!v.empty()) details.package_name = v;
                            } else if (attr_name == "versionName" || attr_res_id == ATTR_VERSION_NAME) {
                                std::string v = get_string_val();
                                if (!v.empty()) details.version_name = v;
                            } else if (attr_name == "versionCode" || attr_res_id == ATTR_VERSION_CODE) {
                                details.version_code = data_val;
                            }
                        } else if (tag_name == "application") {
                            if (attr_name == "label" || attr_res_id == ATTR_LABEL) {
                                if (data_type == VAL_TYPE_STRING) {
                                    std::string v = get_string_val();
                                    if (!v.empty() && v[0] != '@') {
                                        details.label = v;
                                    }
                                } else if (data_type == VAL_TYPE_REFERENCE || data_type == VAL_TYPE_ATTRIBUTE) {
                                    label_res_id = data_val;
                                }
                            } else if (attr_name == "icon" || attr_res_id == ATTR_ICON) {
                                if (data_type == VAL_TYPE_REFERENCE || data_type == VAL_TYPE_ATTRIBUTE) {
                                    icon_res_id = data_val;
                                } else if (data_type == VAL_TYPE_STRING) {
                                    std::string v = get_string_val();
                                    if (!v.empty()) details.icon_format = v;
                                }
                            } else if (attr_name == "roundIcon" || attr_res_id == ATTR_ROUND_ICON) {
                                if (data_type == VAL_TYPE_REFERENCE || data_type == VAL_TYPE_ATTRIBUTE) {
                                    round_icon_res_id = data_val;
                                }
                            }
                        }

                        attr_ptr += attr_size;
                    }
                }
            }
        }

        cursor += chunk_size;
    }

    if (icon_res_id == 0 && round_icon_res_id != 0) {
        icon_res_id = round_icon_res_id;
    }
}

std::string ApkParser::resolve_string_resource(const std::vector<uint8_t>& arsc, uint32_t res_id) {
    ArscTable table(arsc);
    return table.best_string(res_id);
}

std::vector<std::string> ApkParser::resolve_drawable_resource(const std::vector<uint8_t>& arsc, uint32_t res_id) {
    ArscTable table(arsc);
    return table.drawable_paths(res_id);
}

std::optional<ApkDetails> ApkParser::parse_apk_with_reader(
    const RangeReader& reader,
    uint64_t total_size
) {
    std::unordered_map<std::string, RemoteZipEntry> entries;
    if (!parse_central_directory(reader, total_size, entries)) {
        return std::nullopt;
    }

    ApkDetails details;

    // Detect ABIs with libil2cpp.so
    const std::vector<std::string> known_abis = { "arm64-v8a", "armeabi-v7a", "x86_64", "x86" };
    for (const auto& abi : known_abis) {
        if (entries.count("lib/" + abi + "/libil2cpp.so")) {
            details.has_il2cpp = true;
            details.abis.push_back(abi);
        }
    }
    if (!details.has_il2cpp) {
        if (entries.count("assets/bin/Data/Managed/Assembly-CSharp.dll") ||
            entries.count("assets/bin/Data/Managed/mscorlib.dll") ||
            entries.count("assets/bin/Data/Managed/Metadata/global-metadata.dat")) {
            details.has_il2cpp = true;
        }
    }

    // Parse AndroidManifest.xml
    uint32_t icon_res_id = 0;
    uint32_t label_res_id = 0;
    std::string direct_icon_path;
    if (entries.count("AndroidManifest.xml")) {
        std::vector<uint8_t> manifest_data = read_entry_data(reader, entries["AndroidManifest.xml"]);
        if (!manifest_data.empty()) {
            parse_manifest(manifest_data, details, icon_res_id, label_res_id);
            if (!details.icon_format.empty() && details.icon_format.find('/') != std::string::npos) {
                direct_icon_path = details.icon_format;
                details.icon_format.clear();
            }
        }
    }

    // Read resources.arsc only when needed for label or icon resolution
    std::vector<uint8_t> arsc_data;
    if (((details.label.empty() && label_res_id != 0) || icon_res_id != 0) &&
        entries.count("resources.arsc")) {
        arsc_data = read_entry_data(reader, entries["resources.arsc"]);
    }

    std::unique_ptr<ArscTable> arsc_table;
    if (!arsc_data.empty()) {
        arsc_table = std::make_unique<ArscTable>(arsc_data);
    }

    if (details.label.empty() && label_res_id != 0 && arsc_table) {
        details.label = arsc_table->best_string(label_res_id);
    }

    // Recursive helper to load raster icon bytes, resolving adaptive icon XMLs if necessary
    std::function<bool(const std::string&, int)> try_load_icon_entry = [&](const std::string& path, int depth) -> bool {
        if (depth > 3 || path.empty()) return false;
        auto it = entries.find(path);
        if (it == entries.end()) return false;

        std::vector<uint8_t> blob = read_entry_data(reader, it->second);
        if (blob.empty()) return false;

        std::string fmt = sniff_image_format(blob);
        if (!fmt.empty()) {
            details.icon_data = std::move(blob);
            details.icon_format = fmt;
            return true;
        }

        if (to_lower_str(path).ends_with(".xml") && arsc_table) {
            for (uint32_t ref_id : extract_axml_references(blob)) {
                auto nested_paths = arsc_table->drawable_paths(ref_id);
                size_t limit = (std::min<size_t>)(nested_paths.size(), 4);
                for (size_t i = 0; i < limit; ++i) {
                    if (try_load_icon_entry(nested_paths[i], depth + 1)) {
                        return true;
                    }
                }
            }
        }
        return false;
    };

    bool icon_loaded = false;
    if (!direct_icon_path.empty()) {
        icon_loaded = try_load_icon_entry(direct_icon_path, 0);
    }

    if (!icon_loaded && icon_res_id != 0 && arsc_table) {
        for (const auto& path : arsc_table->drawable_paths(icon_res_id)) {
            if (try_load_icon_entry(path, 0)) {
                icon_loaded = true;
                break;
            }
        }
    }

    if (!icon_loaded) {
        const std::vector<std::string> icon_priorities = {
            "res/mipmap-xxxhdpi-v4/ic_launcher.png",
            "res/mipmap-xxhdpi-v4/ic_launcher.png",
            "res/mipmap-xhdpi-v4/ic_launcher.png",
            "res/mipmap-xxxhdpi/ic_launcher.png",
            "res/mipmap-xxhdpi/ic_launcher.png",
            "res/mipmap-xhdpi/ic_launcher.png",
            "res/mipmap-hdpi/ic_launcher.png",
            "res/mipmap-mdpi/ic_launcher.png",
            "res/drawable-xxxhdpi/ic_launcher.png",
            "res/drawable-xxhdpi/ic_launcher.png",
            "res/drawable-xhdpi/ic_launcher.png",
            "res/mipmap-xxxhdpi/ic_launcher_round.png",
            "res/mipmap-xxhdpi/ic_launcher_round.png",
            "res/mipmap-xxhdpi/app_icon.png",
            "res/drawable-xxhdpi/app_icon.png"
        };

        for (const auto& path : icon_priorities) {
            if (try_load_icon_entry(path, 0)) {
                icon_loaded = true;
                break;
            }
        }
    }

    if (!icon_loaded) {
        // Fallback: look for any raster icon/launcher resource, preferring PNG/JPG and larger bitmaps
        struct FallbackCand {
            int score;
            uint64_t size;
            std::string name;
        };
        std::vector<FallbackCand> cands;
        for (const auto& [name, entry] : entries) {
            std::string low = to_lower_str(name);
            bool is_png_jpg = low.ends_with(".png") || low.ends_with(".jpg") || low.ends_with(".jpeg");
            bool is_webp = low.ends_with(".webp");
            if (!is_png_jpg && !is_webp) continue;
            if (low.find("ic_launcher") != std::string::npos ||
                low.find("app_icon") != std::string::npos ||
                (low.rfind("res/", 0) == 0 && low.find("icon") != std::string::npos)) {
                int s = is_png_jpg ? 10 : 5;
                if (low.find("launcher") != std::string::npos) s += 5;
                if (low.find("background") != std::string::npos) s -= 4;
                cands.push_back({ s, entry.uncompressed_size, name });
            }
        }
        std::sort(cands.begin(), cands.end(), [](const FallbackCand& a, const FallbackCand& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.size > b.size;
        });
        size_t limit = (std::min<size_t>)(cands.size(), 4);
        for (size_t i = 0; i < limit; ++i) {
            if (try_load_icon_entry(cands[i].name, 0)) {
                break;
            }
        }
    }

    return details;
}

std::optional<ApkDetails> ApkParser::parse_remote_apk(const std::string& remote_apk_path) {
    uint64_t total_size = AdbManager::instance().get_remote_file_size(remote_apk_path);
    if (total_size < 22) return std::nullopt;

    auto reader = make_remote_reader(remote_apk_path, total_size);
    return parse_apk_with_reader(reader, total_size);
}

std::optional<ApkDetails> ApkParser::parse_local_apk(const std::string& local_apk_path) {
    std::ifstream file(local_apk_path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return std::nullopt;

    uint64_t total_size = static_cast<uint64_t>(file.tellg());
    if (total_size < 22) return std::nullopt;
    file.seekg(0, std::ios::beg);

    auto reader = make_local_reader(file, total_size);
    return parse_apk_with_reader(reader, total_size);
}

std::optional<ApkDetails> ApkParser::fetch_package_details(
    const std::string& package_name,
    const std::string& known_apk_path
) {
    if (!known_apk_path.empty()) {
        auto details = parse_remote_apk(known_apk_path);
        if (details) {
            if (details->package_name.empty()) details->package_name = package_name;
            return details;
        }
    }

    auto apks = AdbManager::instance().get_package_apks(package_name);
    std::optional<ApkDetails> combined;
    for (const auto& apk : apks) {
        if (apk == known_apk_path) continue;
        if (!combined) {
            combined = parse_remote_apk(apk);
            if (combined && combined->package_name.empty()) {
                combined->package_name = package_name;
            }
        } else if (!combined->has_il2cpp) {
            // Check split APKs for native libil2cpp.so
            uint64_t total_size = AdbManager::instance().get_remote_file_size(apk);
            if (total_size >= 22) {
                std::unordered_map<std::string, RemoteZipEntry> entries;
                if (parse_central_directory(make_remote_reader(apk, total_size), total_size, entries)) {
                    for (const auto& abi : { "arm64-v8a", "armeabi-v7a", "x86_64", "x86" }) {
                        if (entries.count(std::string("lib/") + abi + "/libil2cpp.so")) {
                            combined->has_il2cpp = true;
                            if (std::find(combined->abis.begin(), combined->abis.end(), abi) == combined->abis.end()) {
                                combined->abis.push_back(abi);
                            }
                        }
                    }
                }
            }
        }
    }
    return combined;
}

bool ApkParser::fetch_package_icon(
    const std::string& package_name,
    std::vector<uint8_t>& out_icon_data,
    std::string& out_icon_format,
    const std::string& known_apk_path
) {
    out_icon_data.clear();
    out_icon_format.clear();

    auto try_apk = [&](const std::string& path) -> bool {
        if (path.empty()) return false;
        auto details = parse_remote_apk(path);
        if (details && !details->icon_data.empty()) {
            out_icon_data = std::move(details->icon_data);
            out_icon_format = std::move(details->icon_format);
            return true;
        }
        return false;
    };

    if (try_apk(known_apk_path)) return true;

    auto apks = AdbManager::instance().get_package_apks(package_name);
    for (const auto& apk : apks) {
        if (apk == known_apk_path) continue;
        if (try_apk(apk)) return true;
    }
    return false;
}

ApkDumpResult ApkParser::dump_apk_il2cpp(
    const std::string& package_name,
    const std::string& output_base_dir,
    const std::string& preferred_abi,
    ApkProgressCallback progress
) {
    ApkDumpResult res;
    res.package_name = package_name;

    auto report = [&](const std::string& step, const std::string& detail, float pct) {
        if (progress) progress(step, detail, pct);
    };

    report("connect", "Locating APKs for " + package_name + "...", 2.0f);
    std::vector<std::string> apks = AdbManager::instance().get_package_apks(package_name);
    if (apks.empty()) {
        res.error_message = "Package not found or has no APKs on connected device: " + package_name;
        return res;
    }

    report("scan", "Scanning " + std::to_string(apks.size()) + " APK file(s)...", 8.0f);

    struct ApkSource {
        std::string remote_path;
        std::string label;
        uint64_t total_size = 0;
        RangeReader reader;
        std::unordered_map<std::string, RemoteZipEntry> entries;
        std::unordered_map<std::string, std::string> il2cpp_by_abi;
        std::string metadata_entry;
    };

    std::vector<ApkSource> sources;
    for (const auto& path : apks) {
        std::string label = fs::path(path).filename().string();
        res.apks_scanned.push_back(label);

        uint64_t total_size = AdbManager::instance().get_remote_file_size(path);
        if (total_size < 22) continue;

        ApkSource src;
        src.remote_path = path;
        src.label = label;
        src.total_size = total_size;
        src.reader = make_remote_reader(path, total_size);

        if (!parse_central_directory(src.reader, total_size, src.entries)) {
            continue;
        }

        for (const auto& [name, entry] : src.entries) {
            std::string low = to_lower_str(name);
            if (low.ends_with("global-metadata.dat") && src.metadata_entry.empty()) {
                src.metadata_entry = name;
            } else if (name.rfind("lib/", 0) == 0 && name.ends_with("/libil2cpp.so")) {
                std::string mid = name.substr(4, name.size() - 4 - std::strlen("/libil2cpp.so"));
                if (!mid.empty() && mid.find('/') == std::string::npos) {
                    src.il2cpp_by_abi[mid] = name;
                }
            }
        }
        sources.push_back(std::move(src));
    }

    if (sources.empty()) {
        res.error_message = "None of the package APKs could be read as ZIP archives.";
        return res;
    }

    // Choose target ABI: requested ABI first, else arm64-v8a > armeabi-v7a > x86_64 > x86
    const std::vector<std::string> default_order = { "arm64-v8a", "armeabi-v7a", "x86_64", "x86" };
    std::vector<std::string> search_order;
    if (!preferred_abi.empty()) {
        search_order.push_back(preferred_abi);
    } else {
        search_order = default_order;
    }

    ApkSource* chosen_so_src = nullptr;
    std::string chosen_abi;
    std::string chosen_so_entry;

    for (const auto& wanted : search_order) {
        for (auto& src : sources) {
            auto it = src.il2cpp_by_abi.find(wanted);
            if (it != src.il2cpp_by_abi.end()) {
                chosen_so_src = &src;
                chosen_abi = wanted;
                chosen_so_entry = it->second;
                break;
            }
        }
        if (chosen_so_src) break;
    }

    if (!chosen_so_src && preferred_abi.empty()) {
        for (auto& src : sources) {
            if (!src.il2cpp_by_abi.empty()) {
                chosen_so_src = &src;
                chosen_abi = src.il2cpp_by_abi.begin()->first;
                chosen_so_entry = src.il2cpp_by_abi.begin()->second;
                break;
            }
        }
    }

    if (!chosen_so_src) {
        if (!preferred_abi.empty()) {
            std::vector<std::string> avail;
            for (const auto& src : sources) {
                for (const auto& [abi, _] : src.il2cpp_by_abi) {
                    if (std::find(avail.begin(), avail.end(), abi) == avail.end()) avail.push_back(abi);
                }
            }
            if (!avail.empty()) {
                std::string joined;
                for (size_t i = 0; i < avail.size(); ++i) {
                    if (i > 0) joined += ", ";
                    joined += avail[i];
                }
                res.error_message = "Requested ABI '" + preferred_abi + "' not found. Available: " + joined;
                return res;
            }
        }
        res.error_message = "No lib/<abi>/libil2cpp.so found in installed APKs. The app may not use Unity IL2CPP or may download libraries at runtime (try Root Memory mode).";
        return res;
    }

    res.abi = chosen_abi;

    ApkSource* chosen_meta_src = nullptr;
    std::string chosen_meta_entry;
    for (auto& src : sources) {
        if (!src.metadata_entry.empty()) {
            chosen_meta_src = &src;
            chosen_meta_entry = src.metadata_entry;
            break;
        }
    }

    std::error_code fs_ec;
    std::string out_dir = (fs::path(output_base_dir) / package_name).lexically_normal().string();
    fs::create_directories(out_dir, fs_ec);
    res.output_dir = out_dir;

    // Extract libil2cpp.so
    const RemoteZipEntry& so_entry = chosen_so_src->entries.at(chosen_so_entry);
    std::string so_path = (fs::path(out_dir) / "libil2cpp.so").string();

    {
        std::ostringstream ss;
        ss << "Extracting " << chosen_so_entry << " from " << chosen_so_src->label
           << " (" << std::fixed << std::setprecision(1)
           << (static_cast<double>(so_entry.uncompressed_size) / (1024.0 * 1024.0)) << " MB)...";
        report("extract_lib", ss.str(), 15.0f);
    }

    bool so_ok = stream_entry_to_file(
        chosen_so_src->reader,
        so_entry,
        so_path,
        [&](uint64_t written, uint64_t total) {
            float frac = (total > 0) ? static_cast<float>(written) / static_cast<float>(total) : 0.0f;
            float pct = 15.0f + frac * 65.0f;
            std::ostringstream ss;
            ss << "libil2cpp.so (" << std::fixed << std::setprecision(1)
               << (static_cast<double>(written) / (1024.0 * 1024.0)) << " / "
               << (static_cast<double>(total) / (1024.0 * 1024.0)) << " MB)";
            report("extract_lib", ss.str(), pct);
        }
    );

    if (!so_ok || !fs::is_regular_file(so_path, fs_ec) || fs::file_size(so_path, fs_ec) == 0) {
        res.error_message = "Failed to extract " + chosen_so_entry + " from " + chosen_so_src->label;
        return res;
    }

    res.libil2cpp_path = so_path;
    res.libil2cpp_size = fs::file_size(so_path, fs_ec);

    // Check ELF magic
    {
        std::ifstream f(so_path, std::ios::binary);
        char magic[4]{};
        f.read(magic, 4);
        if (f.gcount() < 4 || magic[0] != 0x7F || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F') {
            res.lib_is_packed = true;
            res.warnings.push_back(
                "libil2cpp.so does not start with an ELF header - it appears packed or encrypted. "
                "Use Root Memory mode while the game is running."
            );
            report("extract_lib", "Warning: libil2cpp.so is not a plain ELF (packed/encrypted?)", 81.0f);
        }
    }

    // Extract global-metadata.dat
    if (chosen_meta_src) {
        const RemoteZipEntry& meta_entry = chosen_meta_src->entries.at(chosen_meta_entry);
        std::string meta_path = (fs::path(out_dir) / "global-metadata.dat").string();
        report("metadata", "Extracting " + chosen_meta_entry + " from " + chosen_meta_src->label + "...", 83.0f);

        bool meta_ok = stream_entry_to_file(
            chosen_meta_src->reader,
            meta_entry,
            meta_path,
            [&](uint64_t written, uint64_t total) {
                float frac = (total > 0) ? static_cast<float>(written) / static_cast<float>(total) : 0.0f;
                report("metadata", "Extracting global-metadata.dat...", 83.0f + frac * 12.0f);
            }
        );

        if (meta_ok && fs::is_regular_file(meta_path, fs_ec) && fs::file_size(meta_path, fs_ec) > 0) {
            res.metadata_path = meta_path;
            res.metadata_size = fs::file_size(meta_path, fs_ec);
            auto meta_info = MemoryDumper::read_metadata_header(meta_path);
            std::string repair_msg;
            if (MemoryDumper::normalize_metadata_version(meta_path, meta_info, repair_msg)) {
                res.metadata_version_masked = true;
                res.warnings.push_back(repair_msg);
            }
            res.metadata_version = meta_info.version;
            res.metadata_version_raw = meta_info.version_raw;
            if (!meta_info.is_valid) {
                res.metadata_is_encrypted = true;
                res.warnings.push_back(
                    "global-metadata.dat has a magic mismatch (not 0xFAB11BAF) - it is encrypted or custom-encoded. "
                    "Use Root Memory mode for this game."
                );
                report("metadata", "Warning: global-metadata.dat header magic mismatch (encrypted?)", 96.0f);
            } else {
                report("metadata", "Metadata v" + std::to_string(meta_info.version) + " verified.", 96.0f);
            }
        } else {
            res.warnings.push_back("Failed to extract " + chosen_meta_entry + " from " + chosen_meta_src->label + ".");
        }
    } else {
        res.warnings.push_back(
            "global-metadata.dat was not found inside any APK. It may be downloaded at launch or kept in an asset pack - try Root Memory mode."
        );
        report("metadata", "global-metadata.dat not present in APKs", 96.0f);
    }

    // Write dump.json
    json dump_meta;
    dump_meta["package"] = package_name;
    dump_meta["abi"] = chosen_abi;
    dump_meta["mode"] = "file";
    dump_meta["dumped_at"] = current_timestamp_str();
    dump_meta["apks"] = res.apks_scanned;
    dump_meta["libil2cpp"]["path"] = "libil2cpp.so";
    dump_meta["libil2cpp"]["size"] = res.libil2cpp_size;
    dump_meta["libil2cpp"]["sha256"] = MemoryDumper::calculate_sha256(so_path);
    dump_meta["libil2cpp"]["entry"] = chosen_so_entry;
    dump_meta["libil2cpp"]["apk"] = chosen_so_src->label;
    if (res.lib_is_packed) {
        dump_meta["libil2cpp"]["packed"] = true;
    }

    if (!res.metadata_path.empty()) {
        dump_meta["global_metadata"]["path"] = "global-metadata.dat";
        dump_meta["global_metadata"]["size"] = res.metadata_size;
        dump_meta["global_metadata"]["version"] = res.metadata_version;
        dump_meta["global_metadata"]["version_raw"] = res.metadata_version_raw;
        dump_meta["global_metadata"]["version_repaired"] = res.metadata_version_masked;
        dump_meta["global_metadata"]["encrypted"] = res.metadata_is_encrypted;
        dump_meta["global_metadata"]["sha256"] = MemoryDumper::calculate_sha256(res.metadata_path);
        dump_meta["global_metadata"]["entry"] = chosen_meta_entry;
        dump_meta["global_metadata"]["apk"] = chosen_meta_src->label;
    }

    dump_meta["output_dir"] = out_dir;
    dump_meta["warnings"] = res.warnings;

    std::ofstream dump_json((fs::path(out_dir) / "dump.json").string(), std::ios::trunc);
    if (dump_json.is_open()) {
        dump_json << dump_meta.dump(2);
    }

    report("done", "APK extraction complete! Saved to " + out_dir, 100.0f);
    res.success = true;
    return res;
}

std::vector<uint8_t> ApkParser::extract_remote_entry(const std::string& remote_apk_path,
                                                     const std::string& entry_filename,
                                                     uint64_t file_total_size) {
    uint64_t total_size = file_total_size ? file_total_size : AdbManager::instance().get_remote_file_size(remote_apk_path);
    if (total_size < 22) return {};

    auto reader = make_remote_reader(remote_apk_path, total_size);
    std::unordered_map<std::string, RemoteZipEntry> entries;
    if (!parse_central_directory(reader, total_size, entries)) return {};
    auto it = entries.find(entry_filename);
    if (it == entries.end()) return {};

    return read_entry_data(reader, it->second);
}

std::vector<uint8_t> ApkParser::extract_local_entry(const std::string& local_apk_path,
                                                    const std::string& entry_filename) {
    std::ifstream file(local_apk_path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return {};
    uint64_t total_size = static_cast<uint64_t>(file.tellg());
    if (total_size < 22) return {};
    file.seekg(0, std::ios::beg);

    auto reader = make_local_reader(file, total_size);
    std::unordered_map<std::string, RemoteZipEntry> entries;
    if (!parse_central_directory(reader, total_size, entries)) return {};
    auto it = entries.find(entry_filename);
    if (it == entries.end()) return {};

    return read_entry_data(reader, it->second);
}

} // namespace bluedump::core
