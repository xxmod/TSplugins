#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace ts3steam {

/// 从 Steam 二进制 appinfo.vdf 内存缓冲区解析指定 AppID 的原生中文名称
/// 优先返回简体中文 (schinese)，其次繁体中文 (tchinese)；未找到或格式无效返回 std::nullopt
std::optional<std::string> ParseLocalizedNameFromAppInfoBuffer(
    uint32_t target_app_id,
    const uint8_t* data,
    size_t size);

/// 从 Steam 根目录的 appcache/appinfo.vdf 读取并解析指定 AppID 的原生中文名称
std::optional<std::string> ResolveLocalizedNameFromAppInfoFile(
    uint32_t target_app_id,
    const std::filesystem::path& steam_root);

} // namespace ts3steam
