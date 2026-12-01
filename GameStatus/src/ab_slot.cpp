#include "ab_slot.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <cctype>
#include <charconv>
#include <fstream>
#include <vector>

namespace ts3steam {

namespace {

std::string_view Trim(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string ToLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ParseBool(std::string_view sv, bool fallback) {
    const std::string lower = ToLowerAscii(Trim(sv));
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        return false;
    }
    return fallback;
}

struct SemVerParts {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;
};

SemVerParts ParseSemVerParts(std::string_view sv) {
    sv = Trim(sv);
    if (!sv.empty() && (sv.front() == 'v' || sv.front() == 'V')) {
        sv.remove_prefix(1);
    }
    // 截断预发布或构建后缀（例如 -rc.1 / +build）
    const size_t suffix_pos = sv.find_first_of("-+");
    if (suffix_pos != std::string_view::npos) {
        sv = sv.substr(0, suffix_pos);
    }

    SemVerParts parts;
    uint32_t* targets[3] = {&parts.major, &parts.minor, &parts.patch};
    size_t pos = 0;
    for (size_t idx = 0; idx < 3 && pos <= sv.size(); ++idx) {
        size_t dot = sv.find('.', pos);
        if (dot == std::string_view::npos) {
            dot = sv.size();
        }
        const std::string_view seg = Trim(sv.substr(pos, dot - pos));
        if (!seg.empty()) {
            uint32_t val = 0;
            const auto res = std::from_chars(seg.data(), seg.data() + seg.size(), val);
            if (res.ec == std::errc{} && res.ptr == seg.data() + seg.size()) {
                *targets[idx] = val;
            }
        }
        if (dot == sv.size()) {
            break;
        }
        pos = dot + 1;
    }
    return parts;
}

void SkipJsonWhitespace(std::string_view json, size_t& pos) {
    while (pos < json.size()) {
        const unsigned char c = static_cast<unsigned char>(json[pos]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++pos;
        } else {
            break;
        }
    }
}

bool ParseJsonString(std::string_view json, size_t& pos, std::string& out) {
    SkipJsonWhitespace(json, pos);
    if (pos >= json.size() || json[pos] != '"') {
        return false;
    }
    ++pos;
    out.clear();
    while (pos < json.size()) {
        const char ch = json[pos++];
        if (ch == '"') {
            return true;
        }
        if (ch == '\\') {
            if (pos >= json.size()) {
                return false;
            }
            const char esc = json[pos++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(ch);
        }
    }
    return false;
}

bool SkipJsonValue(std::string_view json, size_t& pos) {
    SkipJsonWhitespace(json, pos);
    if (pos >= json.size()) {
        return false;
    }
    const char ch = json[pos];
    if (ch == '"') {
        std::string dummy;
        return ParseJsonString(json, pos, dummy);
    }
    if (ch == '{' || ch == '[') {
        const char open = ch;
        const char close = (ch == '{') ? '}' : ']';
        int depth = 0;
        while (pos < json.size()) {
            const char cur = json[pos];
            if (cur == '"') {
                std::string dummy;
                if (!ParseJsonString(json, pos, dummy)) {
                    return false;
                }
                continue;
            }
            if (cur == open) {
                ++depth;
            } else if (cur == close) {
                --depth;
                if (depth == 0) {
                    ++pos;
                    return true;
                }
            }
            ++pos;
        }
        return false;
    }
    while (pos < json.size()) {
        const char cur = json[pos];
        if (cur == ',' || cur == '}' || cur == ']' || cur == ' ' || cur == '\t' || cur == '\r' || cur == '\n') {
            return true;
        }
        ++pos;
    }
    return true;
}

bool IsValidSha256Hex(std::string_view sv) {
    if (sv.size() != 64) {
        return false;
    }
    for (unsigned char c : sv) {
        if (!std::isxdigit(c)) {
            return false;
        }
    }
    return true;
}

std::wstring ToLowerWide(std::wstring_view ws) {
    std::wstring out;
    out.reserve(ws.size());
    for (wchar_t c : ws) {
        if (c >= L'A' && c <= L'Z') {
            out.push_back(static_cast<wchar_t>(c - L'A' + L'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

} // namespace

SlotId OtherSlot(SlotId slot) {
    return (slot == SlotId::A) ? SlotId::B : SlotId::A;
}

const char* SlotName(SlotId slot) {
    return (slot == SlotId::A) ? "a" : "b";
}

const wchar_t* SlotDirName(SlotId slot) {
    return (slot == SlotId::A) ? L"slot_a" : L"slot_b";
}

SlotState ParseSlotState(std::string_view content) {
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.remove_prefix(3);
    }

    SlotState state;
    size_t start = 0;
    while (start <= content.size()) {
        size_t end = content.find('\n', start);
        if (end == std::string_view::npos) {
            end = content.size();
        }
        const std::string_view line = Trim(content.substr(start, end - start));
        if (!line.empty() && line.front() != ';' && line.front() != '#' && line.front() != '[') {
            const size_t eq = line.find('=');
            if (eq != std::string_view::npos) {
                const std::string key = ToLowerAscii(Trim(line.substr(0, eq)));
                const std::string_view val = Trim(line.substr(eq + 1));
                if (key == "active") {
                    const std::string lower_val = ToLowerAscii(val);
                    if (lower_val == "b" || lower_val == "slot_b") {
                        state.active = SlotId::B;
                    } else if (lower_val == "a" || lower_val == "slot_a") {
                        state.active = SlotId::A;
                    }
                } else if (key == "pending") {
                    state.pending = ParseBool(val, state.pending);
                } else if (key == "version") {
                    state.version = std::string(val);
                }
            }
        }
        if (end == content.size()) {
            break;
        }
        start = end + 1;
    }
    return state;
}

std::string SerializeSlotState(const SlotState& state) {
    std::string out;
    out.reserve(64);
    out.append("active=");
    out.append(SlotName(state.active));
    out.append("\npending=");
    out.append(state.pending ? "true" : "false");
    out.append("\nversion=");
    out.append(state.version);
    out.push_back('\n');
    return out;
}

SlotState LoadSlotStateFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        return {};
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return {};
    }
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return ParseSlotState(content);
}

bool AtomicWriteBytes(const std::filesystem::path& target, const uint8_t* data, size_t size) {
    if (target.empty()) {
        return false;
    }
    std::error_code ec;
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }

    std::filesystem::path tmp = target;
    tmp += L".tmp";

    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        if (size > 0 && data) {
            ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
        ofs.close();
    }

    if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }

    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

bool SaveSlotStateFileAtomic(const std::filesystem::path& path, const SlotState& state) {
    const std::string text = SerializeSlotState(state);
    return AtomicWriteBytes(
        path, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

int CompareSemVer(std::string_view a, std::string_view b) {
    const SemVerParts pa = ParseSemVerParts(a);
    const SemVerParts pb = ParseSemVerParts(b);
    if (pa.major != pb.major) {
        return (pa.major < pb.major) ? -1 : 1;
    }
    if (pa.minor != pb.minor) {
        return (pa.minor < pb.minor) ? -1 : 1;
    }
    if (pa.patch != pb.patch) {
        return (pa.patch < pb.patch) ? -1 : 1;
    }
    return 0;
}

std::optional<CoreManifest> ParseCoreManifestJson(std::string_view json) {
    if (json.size() >= 3 &&
        static_cast<unsigned char>(json[0]) == 0xEF &&
        static_cast<unsigned char>(json[1]) == 0xBB &&
        static_cast<unsigned char>(json[2]) == 0xBF) {
        json.remove_prefix(3);
    }

    size_t pos = 0;
    SkipJsonWhitespace(json, pos);
    if (pos >= json.size() || json[pos] != '{') {
        return std::nullopt;
    }
    ++pos;

    CoreManifest manifest;
    while (pos < json.size()) {
        SkipJsonWhitespace(json, pos);
        if (pos >= json.size()) {
            return std::nullopt;
        }
        if (json[pos] == '}') {
            ++pos;
            break;
        }

        std::string key;
        if (!ParseJsonString(json, pos, key)) {
            return std::nullopt;
        }
        SkipJsonWhitespace(json, pos);
        if (pos >= json.size() || json[pos] != ':') {
            return std::nullopt;
        }
        ++pos;
        SkipJsonWhitespace(json, pos);

        if (key == "version" || key == "url" || key == "sha256") {
            std::string val;
            if (!ParseJsonString(json, pos, val)) {
                return std::nullopt;
            }
            if (key == "version") {
                manifest.version = std::move(val);
            } else if (key == "url") {
                manifest.url = std::move(val);
            } else {
                manifest.sha256 = ToLowerAscii(val);
            }
        } else if (key == "api_version") {
            const size_t num_start = pos;
            while (pos < json.size() &&
                   (std::isdigit(static_cast<unsigned char>(json[pos])) || json[pos] == '-')) {
                ++pos;
            }
            if (pos == num_start) {
                return std::nullopt;
            }
            int parsed = 0;
            const auto res = std::from_chars(json.data() + num_start, json.data() + pos, parsed);
            if (res.ec != std::errc{} || res.ptr != json.data() + pos) {
                return std::nullopt;
            }
            manifest.api_version = parsed;
        } else {
            if (!SkipJsonValue(json, pos)) {
                return std::nullopt;
            }
        }

        SkipJsonWhitespace(json, pos);
        if (pos < json.size() && json[pos] == ',') {
            ++pos;
            continue;
        }
        if (pos < json.size() && json[pos] == '}') {
            ++pos;
            break;
        }
        return std::nullopt;
    }

    if (manifest.version.empty() ||
        manifest.api_version <= 0 ||
        manifest.url.empty() ||
        !IsValidSha256Hex(manifest.sha256)) {
        return std::nullopt;
    }
    return manifest;
}

std::string ComputeSha256Hex(const uint8_t* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD hash_obj_size = 0;
    DWORD cb_data = 0;
    std::string hex;

    NTSTATUS status = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (!BCRYPT_SUCCESS(status)) {
        return {};
    }

    status = BCryptGetProperty(
        alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hash_obj_size), sizeof(DWORD), &cb_data, 0);
    if (!BCRYPT_SUCCESS(status) || hash_obj_size == 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }

    std::vector<uint8_t> hash_obj(hash_obj_size);
    status = BCryptCreateHash(
        alg, &hash, hash_obj.data(), static_cast<ULONG>(hash_obj.size()), nullptr, 0, 0);
    if (!BCRYPT_SUCCESS(status)) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }

    // 分块喂入数据以兼容大文件并避免 ULONG 截断
    size_t offset = 0;
    constexpr size_t kChunk = 64u * 1024u * 1024u;
    while (offset < size) {
        const size_t step = (size - offset > kChunk) ? kChunk : (size - offset);
        status = BCryptHashData(
            hash,
            const_cast<PUCHAR>(data + offset),
            static_cast<ULONG>(step),
            0);
        if (!BCRYPT_SUCCESS(status)) {
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(alg, 0);
            return {};
        }
        offset += step;
    }

    std::array<uint8_t, 32> digest{};
    status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);

    if (!BCRYPT_SUCCESS(status)) {
        return {};
    }

    static constexpr char kHexDigits[] = "0123456789abcdef";
    hex.reserve(64);
    for (uint8_t byte : digest) {
        hex.push_back(kHexDigits[(byte >> 4) & 0x0F]);
        hex.push_back(kHexDigits[byte & 0x0F]);
    }
    return hex;
}

std::string ComputeFileSha256Hex(const std::filesystem::path& path) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        return {};
    }
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return {};
    }
    const std::streamoff file_size = ifs.tellg();
    if (file_size < 0) {
        return {};
    }
    ifs.seekg(0, std::ios::beg);

    std::vector<uint8_t> buf(static_cast<size_t>(file_size));
    if (file_size > 0) {
        ifs.read(reinterpret_cast<char*>(buf.data()), file_size);
        if (!ifs.good()) {
            return {};
        }
    }
    return ComputeSha256Hex(buf.data(), buf.size());
}

std::optional<SelfSlotInfo> DetectSelfSlot(const std::filesystem::path& module_path) {
    if (module_path.empty()) {
        return std::nullopt;
    }
    const std::filesystem::path slot_dir = module_path.parent_path();
    if (slot_dir.empty()) {
        return std::nullopt;
    }
    const std::wstring folder = ToLowerWide(slot_dir.filename().wstring());
    const std::filesystem::path ab_root = slot_dir.parent_path();
    if (ab_root.empty()) {
        return std::nullopt;
    }

    if (folder == L"slot_a") {
        return SelfSlotInfo{ab_root, SlotId::A};
    }
    if (folder == L"slot_b") {
        return SelfSlotInfo{ab_root, SlotId::B};
    }
    return std::nullopt;
}

} // namespace ts3steam
