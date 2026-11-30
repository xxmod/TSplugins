#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace ts3denoise {

struct UserDenoiseRule {
    std::string remark;
    bool enabled = true;
    float atten_lim_db = 25.0f;
    float post_filter_beta = 0.0f;
    bool highpass_80hz = true;
    float makeup_gain_db = 0.0f;
};

struct PluginConfig {
    bool global_enabled = true;
    float default_atten_lim_db = 25.0f;
    float default_post_filter_beta = 0.0f;
    bool default_highpass_80hz = true;
    float default_makeup_gain_db = 0.0f;
    uint32_t reset_after_silence_ms = 1500;
    UserDenoiseRule capture{"", false, 25.0f, 0.0f, true, 0.0f};
    std::map<std::string, UserDenoiseRule> users;
};

std::filesystem::path Utf8ToPath(const std::string& utf8);
std::string PathToUtf8(const std::filesystem::path& path);

UserDenoiseRule MakeDefaultRule(const PluginConfig& cfg, const std::string& remark = "");
void ClampRule(UserDenoiseRule& rule);
void ClampConfig(PluginConfig& cfg);

std::string StrengthLabel(float atten_lim_db);

std::string SerializeConfigJson(const PluginConfig& cfg);
PluginConfig ParseConfigJson(const std::string& json_text, bool* ok = nullptr);

PluginConfig LoadConfig(const std::filesystem::path& path, bool* loaded_ok = nullptr);
bool SaveConfigAtomic(const std::filesystem::path& path, const PluginConfig& cfg);
bool EnsureConfigFileExists(const std::filesystem::path& path, const PluginConfig& default_cfg);

} // namespace ts3denoise
