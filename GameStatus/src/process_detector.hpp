#pragma once

#include "config.hpp"

#include <optional>
#include <string>
#include <vector>

namespace ts3steam {

/// 按 aliases 从上到下的优先级顺序，不区分大小写匹配 running_exes 中的进程名
std::optional<std::string> MatchRunningProcessAlias(
    const std::vector<std::string>& running_exes,
    const std::vector<ProcessAlias>& aliases);

/// 枚举当前 Windows 系统中所有运行中进程的可执行文件名（UTF-8，例如 "League of Legends.exe"）
std::vector<std::string> EnumerateRunningProcessNames();

/// 枚举当前进程并按 aliases 优先级返回命中的展示名称
std::optional<std::string> QueryRunningProcessDisplayName(
    const std::vector<ProcessAlias>& aliases);

} // namespace ts3steam
