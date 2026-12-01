#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace ts3steam {

/// 统计 UTF-8 字符串中的 Unicode 码点数量（以非续字节计数，容错处理非法序列）
size_t CountUtf8CodePoints(std::string_view utf8);

/// 按完整 UTF-8 码点边界安全截断字符串，最多保留 max_code_points 个码点
std::string TruncateUtf8CodePoints(std::string_view utf8, size_t max_code_points);

/// 校验字符串是否为合法 UTF-8 字节序列（主要用于单元测试与防御检查）
bool IsValidUtf8(std::string_view utf8);

/// 格式化附加游戏名的客户端昵称：
/// 按 format_template（需包含 {game} 和 {name}，缺省回退 "[{game}]{name}"）拼接。
/// 优先保留完整的 base_nickname 与模板固定字符，若总长度超过 max_code_points 则安全截断 game_name。
/// 当剩余可用空间小于 1 个字符、原昵称为空或游戏名为空时返回 std::nullopt。
std::optional<std::string> FormatGameNickname(
    std::string_view base_nickname,
    std::string_view game_name,
    std::string_view format_template,
    size_t max_code_points,
    bool use_ellipsis);

/// 若 nickname 已包含按 format_template 拼接出的当前游戏标签（例如 "[CS2]张三" 或 "[CS2][CS2]张三"），
/// 则剥离最外层重复的标签以恢复原昵称（剥离后若为空则保留原串避免空昵称）。
std::string StripFormattedGameTag(
    std::string_view nickname,
    std::string_view game_name,
    std::string_view format_template);

} // namespace ts3steam
