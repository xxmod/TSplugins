#include "config.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace ts3denoise {
namespace {

float ClampFloat(float v, float lo, float hi) {
    if (!std::isfinite(v)) {
        return lo;
    }
    return std::max(lo, std::min(hi, v));
}

void AppendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string EscapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buf[7]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string FormatFloat(float v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
    std::string s(buf);
    auto dot = s.find('.');
    if (dot != std::string::npos) {
        while (s.size() > dot + 2 && s.back() == '0') {
            s.pop_back();
        }
    }
    return s;
}

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : src_(src) {
        if (src_.size() >= 3 &&
            static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    void SkipWs() {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' ||
                src_[pos_] == '\r' || src_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool AtEnd() {
        SkipWs();
        return pos_ >= src_.size();
    }

    bool ConsumeChar(char c) {
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    char PeekChar() {
        SkipWs();
        return pos_ < src_.size() ? src_[pos_] : '\0';
    }

    bool ParseString(std::string& out) {
        SkipWs();
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            char ch = src_[pos_++];
            if (ch == '"') {
                return true;
            }
            if (ch == '\\') {
                if (pos_ >= src_.size()) {
                    return false;
                }
                char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) {
                            return false;
                        }
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos_ + 1 < src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t low = 0;
                                if (!ParseHex4(low)) {
                                    return false;
                                }
                                if (low >= 0xDC00u && low <= 0xDFFFu) {
                                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                                }
                            }
                        }
                        AppendUtf8Codepoint(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(ch);
            }
        }
        return false;
    }

    bool ParseBool(bool& out) {
        SkipWs();
        if (src_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = true;
            return true;
        }
        if (src_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = false;
            return true;
        }
        return false;
    }

    bool ParseNumber(double& out) {
        SkipWs();
        if (pos_ >= src_.size()) {
            return false;
        }
        const char* start = src_.c_str() + pos_;
        char* end = nullptr;
        double val = std::strtod(start, &end);
        if (end == start || !std::isfinite(val)) {
            return false;
        }
        pos_ += static_cast<size_t>(end - start);
        out = val;
        return true;
    }

    bool SkipValue() {
        char c = PeekChar();
        if (c == '\0') {
            return false;
        }
        if (c == '"') {
            std::string dummy;
            return ParseString(dummy);
        }
        if (c == '{') {
            ++pos_;
            if (ConsumeChar('}')) {
                return true;
            }
            while (true) {
                std::string k;
                if (!ParseString(k) || !ConsumeChar(':') || !SkipValue()) {
                    return false;
                }
                if (ConsumeChar(',')) {
                    continue;
                }
                return ConsumeChar('}');
            }
        }
        if (c == '[') {
            ++pos_;
            if (ConsumeChar(']')) {
                return true;
            }
            while (true) {
                if (!SkipValue()) {
                    return false;
                }
                if (ConsumeChar(',')) {
                    continue;
                }
                return ConsumeChar(']');
            }
        }
        if (c == 't' || c == 'f') {
            bool b = false;
            return ParseBool(b);
        }
        if (c == 'n') {
            if (src_.compare(pos_, 4, "null") == 0) {
                pos_ += 4;
                return true;
            }
            return false;
        }
        double num = 0.0;
        return ParseNumber(num);
    }

private:
    bool ParseHex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) {
            return false;
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        out = v;
        return true;
    }

    const std::string& src_;
    size_t pos_ = 0;
};

bool ParseUserRuleObject(
    JsonParser& p,
    const PluginConfig& defaults,
    bool default_enabled,
    UserDenoiseRule& out) {
    if (!p.ConsumeChar('{')) {
        return false;
    }
    out = MakeDefaultRule(defaults);
    out.enabled = default_enabled;
    if (p.ConsumeChar('}')) {
        return true;
    }
    while (true) {
        std::string key;
        if (!p.ParseString(key) || !p.ConsumeChar(':')) {
            return false;
        }
        if (key == "remark") {
            if (!p.ParseString(out.remark)) {
                return false;
            }
        } else if (key == "enabled") {
            if (!p.ParseBool(out.enabled)) {
                return false;
            }
        } else if (key == "atten_lim_db") {
            double num = 0.0;
            if (!p.ParseNumber(num)) {
                return false;
            }
            out.atten_lim_db = static_cast<float>(num);
        } else if (key == "post_filter_beta") {
            double num = 0.0;
            if (!p.ParseNumber(num)) {
                return false;
            }
            out.post_filter_beta = static_cast<float>(num);
        } else if (key == "highpass_80hz") {
            if (!p.ParseBool(out.highpass_80hz)) {
                return false;
            }
        } else if (key == "makeup_gain_db") {
            double num = 0.0;
            if (!p.ParseNumber(num)) {
                return false;
            }
            out.makeup_gain_db = static_cast<float>(num);
        } else {
            if (!p.SkipValue()) {
                return false;
            }
        }
        if (p.ConsumeChar(',')) {
            continue;
        }
        return p.ConsumeChar('}');
    }
}

bool ParseUsersMapObject(JsonParser& p, PluginConfig& cfg) {
    if (!p.ConsumeChar('{')) {
        return false;
    }
    cfg.users.clear();
    if (p.ConsumeChar('}')) {
        return true;
    }
    while (true) {
        std::string uid;
        if (!p.ParseString(uid) || !p.ConsumeChar(':')) {
            return false;
        }
        UserDenoiseRule rule;
        if (!ParseUserRuleObject(p, cfg, true, rule)) {
            return false;
        }
        if (!uid.empty()) {
            ClampRule(rule);
            cfg.users[uid] = std::move(rule);
        }
        if (p.ConsumeChar(',')) {
            continue;
        }
        return p.ConsumeChar('}');
    }
}

void WriteRuleFields(
    std::ostringstream& os,
    const UserDenoiseRule& r,
    bool include_remark,
    const char* indent) {
    if (include_remark) {
        os << indent << "\"remark\": " << EscapeJsonString(r.remark) << ",\n";
    }
    os << indent << "\"enabled\": " << (r.enabled ? "true" : "false") << ",\n";
    os << indent << "\"atten_lim_db\": " << FormatFloat(r.atten_lim_db) << ",\n";
    os << indent << "\"post_filter_beta\": " << FormatFloat(r.post_filter_beta) << ",\n";
    os << indent << "\"highpass_80hz\": " << (r.highpass_80hz ? "true" : "false") << ",\n";
    os << indent << "\"makeup_gain_db\": " << FormatFloat(r.makeup_gain_db) << "\n";
}

} // namespace

std::filesystem::path Utf8ToPath(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) {
        return std::filesystem::path(utf8);
    }
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), wlen);
    return std::filesystem::path(wide);
}

std::string PathToUtf8(const std::filesystem::path& path) {
    const std::wstring wide = path.wstring();
    if (wide.empty()) {
        return {};
    }
    int ulen = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (ulen <= 0) {
        return {};
    }
    std::string utf8(static_cast<size_t>(ulen), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), utf8.data(), ulen, nullptr, nullptr);
    return utf8;
}

UserDenoiseRule MakeDefaultRule(const PluginConfig& cfg, const std::string& remark) {
    UserDenoiseRule rule;
    rule.remark = remark;
    rule.enabled = true;
    rule.atten_lim_db = cfg.default_atten_lim_db;
    rule.post_filter_beta = cfg.default_post_filter_beta;
    rule.highpass_80hz = cfg.default_highpass_80hz;
    rule.makeup_gain_db = cfg.default_makeup_gain_db;
    ClampRule(rule);
    return rule;
}

void ClampRule(UserDenoiseRule& rule) {
    rule.atten_lim_db = ClampFloat(rule.atten_lim_db, 0.0f, 100.0f);
    rule.post_filter_beta = ClampFloat(rule.post_filter_beta, 0.0f, 0.05f);
    rule.makeup_gain_db = ClampFloat(rule.makeup_gain_db, -12.0f, 18.0f);
}

void ClampConfig(PluginConfig& cfg) {
    cfg.default_atten_lim_db = ClampFloat(cfg.default_atten_lim_db, 0.0f, 100.0f);
    cfg.default_post_filter_beta = ClampFloat(cfg.default_post_filter_beta, 0.0f, 0.05f);
    cfg.default_makeup_gain_db = ClampFloat(cfg.default_makeup_gain_db, -12.0f, 18.0f);
    if (cfg.reset_after_silence_ms < 200) {
        cfg.reset_after_silence_ms = 200;
    } else if (cfg.reset_after_silence_ms > 30000) {
        cfg.reset_after_silence_ms = 30000;
    }
    ClampRule(cfg.capture);
    for (auto& kv : cfg.users) {
        ClampRule(kv.second);
    }
}

std::string StrengthLabel(float atten_lim_db) {
    if (atten_lim_db >= 99.5f) {
        return "强力(无限制)";
    }
    if (std::fabs(atten_lim_db - 15.0f) < 0.5f) {
        return "轻度(15dB)";
    }
    if (std::fabs(atten_lim_db - 25.0f) < 0.5f) {
        return "标准(25dB)";
    }
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "自定义(%.0fdB)", static_cast<double>(atten_lim_db));
    return std::string(buf);
}

std::string SerializeConfigJson(const PluginConfig& raw_cfg) {
    PluginConfig cfg = raw_cfg;
    ClampConfig(cfg);

    std::ostringstream os;
    os << "{\n";
    os << "  \"global_enabled\": " << (cfg.global_enabled ? "true" : "false") << ",\n";
    os << "  \"default_atten_lim_db\": " << FormatFloat(cfg.default_atten_lim_db) << ",\n";
    os << "  \"default_post_filter_beta\": " << FormatFloat(cfg.default_post_filter_beta) << ",\n";
    os << "  \"default_highpass_80hz\": " << (cfg.default_highpass_80hz ? "true" : "false") << ",\n";
    os << "  \"default_makeup_gain_db\": " << FormatFloat(cfg.default_makeup_gain_db) << ",\n";
    os << "  \"reset_after_silence_ms\": " << cfg.reset_after_silence_ms << ",\n";
    os << "  \"capture\": {\n";
    WriteRuleFields(os, cfg.capture, false, "    ");
    os << "  },\n";
    os << "  \"users\": {";

    if (cfg.users.empty()) {
        os << "}\n";
    } else {
        os << "\n";
        size_t idx = 0;
        const size_t total = cfg.users.size();
        for (const auto& kv : cfg.users) {
            const auto& uid = kv.first;
            const auto& r = kv.second;
            os << "    " << EscapeJsonString(uid) << ": {\n";
            WriteRuleFields(os, r, true, "      ");
            os << "    }" << (++idx < total ? "," : "") << "\n";
        }
        os << "  }\n";
    }
    os << "}\n";
    return os.str();
}

PluginConfig ParseConfigJson(const std::string& json_text, bool* ok) {
    PluginConfig cfg;
    JsonParser p(json_text);

    auto fail = [&]() -> PluginConfig {
        if (ok) {
            *ok = false;
        }
        return PluginConfig{};
    };

    if (!p.ConsumeChar('{')) {
        return fail();
    }
    if (!p.ConsumeChar('}')) {
        while (true) {
            std::string key;
            if (!p.ParseString(key) || !p.ConsumeChar(':')) {
                return fail();
            }
            if (key == "global_enabled") {
                if (!p.ParseBool(cfg.global_enabled)) {
                    return fail();
                }
            } else if (key == "default_atten_lim_db") {
                double num = 0.0;
                if (!p.ParseNumber(num)) {
                    return fail();
                }
                cfg.default_atten_lim_db = static_cast<float>(num);
            } else if (key == "default_post_filter_beta") {
                double num = 0.0;
                if (!p.ParseNumber(num)) {
                    return fail();
                }
                cfg.default_post_filter_beta = static_cast<float>(num);
            } else if (key == "default_highpass_80hz") {
                if (!p.ParseBool(cfg.default_highpass_80hz)) {
                    return fail();
                }
            } else if (key == "default_makeup_gain_db") {
                double num = 0.0;
                if (!p.ParseNumber(num)) {
                    return fail();
                }
                cfg.default_makeup_gain_db = static_cast<float>(num);
            } else if (key == "reset_after_silence_ms") {
                double num = 0.0;
                if (!p.ParseNumber(num) || num < 0.0) {
                    return fail();
                }
                cfg.reset_after_silence_ms = static_cast<uint32_t>(num);
            } else if (key == "capture") {
                if (!ParseUserRuleObject(p, cfg, false, cfg.capture)) {
                    return fail();
                }
            } else if (key == "users") {
                if (!ParseUsersMapObject(p, cfg)) {
                    return fail();
                }
            } else {
                if (!p.SkipValue()) {
                    return fail();
                }
            }
            if (p.ConsumeChar(',')) {
                continue;
            }
            if (!p.ConsumeChar('}')) {
                return fail();
            }
            break;
        }
    }

    if (!p.AtEnd()) {
        return fail();
    }

    ClampConfig(cfg);
    if (ok) {
        *ok = true;
    }
    return cfg;
}

PluginConfig LoadConfig(const std::filesystem::path& path, bool* loaded_ok) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        if (loaded_ok) {
            *loaded_ok = false;
        }
        return PluginConfig{};
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ParseConfigJson(ss.str(), loaded_ok);
}

bool SaveConfigAtomic(const std::filesystem::path& path, const PluginConfig& cfg) {
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    std::filesystem::path tmp_path = path;
    tmp_path += L".tmp";

    const std::string content = SerializeConfigJson(cfg);
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            return false;
        }
    }

    if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    return true;
}

bool EnsureConfigFileExists(const std::filesystem::path& path, const PluginConfig& default_cfg) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return true;
    }
    return SaveConfigAtomic(path, default_cfg);
}

} // namespace ts3denoise
