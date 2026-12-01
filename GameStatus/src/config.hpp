#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ts3steam {

struct ProcessAlias {
    std::string exe_name;
    std::string display_name;
};

struct PluginConfig {
    bool enabled = true;
    std::string format = "[{game}]{name}";
    size_t max_length = 30;
    bool truncate_ellipsis = false;
    uint32_t debounce_ms = 1000;
    uint32_t process_poll_ms = 3000;
    bool prefer_chinese_name = true;
    bool fallback_unknown_app = false;
    bool auto_update_rules = true;
    std::string rules_url = "https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/rules.ini";
    bool auto_update_core = true;
    std::string core_manifest_url = "https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/release/manifest.json";
    bool idle_away_enabled = true;
    uint32_t idle_away_minutes = 5;
    std::string idle_away_text = "离开";
    std::unordered_set<uint32_t> ignore_app_ids;
    std::unordered_map<uint32_t, std::string> aliases;
    std::vector<ProcessAlias> process_aliases;
};

struct RemoteRules {
    std::unordered_set<uint32_t> ignore_app_ids;
    std::unordered_map<uint32_t, std::string> aliases;
    std::vector<ProcessAlias> process_aliases;

    bool IsEmpty() const {
        return ignore_app_ids.empty() && aliases.empty() && process_aliases.empty();
    }
};

/// 生成默认的 UTF-8 配置文件内容
std::string DefaultConfigContent();

/// 解析 UTF-8 INI 配置文本（容忍 BOM、注释与 CRLF，且保留 format= 的两端空格）
PluginConfig ParseConfigString(std::string_view content);

/// 从磁盘加载配置文件；若不存在则自动写入默认配置后返回
PluginConfig LoadOrCreateConfig(const std::filesystem::path& path);

/// 仅解析云端 rules.ini 中的规则节（忽略 [General]）
RemoteRules ParseRemoteRulesString(std::string_view content);

/// 从本地缓存文件读取云端规则；文件不存在或无效时返回空规则
RemoteRules LoadRemoteRulesFile(const std::filesystem::path& path);

/// 将云端规则合并到本地配置中（本地配置始终拥有更高优先级）
PluginConfig MergeRemoteRules(const PluginConfig& local_cfg, const RemoteRules& remote);

} // namespace ts3steam
