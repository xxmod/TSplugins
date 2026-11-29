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
    std::unordered_set<uint32_t> ignore_app_ids;
    std::unordered_map<uint32_t, std::string> aliases;
    std::vector<ProcessAlias> process_aliases;
};

/// 生成默认的 UTF-8 配置文件内容
std::string DefaultConfigContent();

/// 解析 UTF-8 INI 配置文本（容忍 BOM、注释与 CRLF，且保留 separator= 的两端空格）
PluginConfig ParseConfigString(std::string_view content);

/// 从磁盘加载配置文件；若不存在则自动写入默认配置后返回
PluginConfig LoadOrCreateConfig(const std::filesystem::path& path);

} // namespace ts3steam
