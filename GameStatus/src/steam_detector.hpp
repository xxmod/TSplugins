#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ts3steam {

/// 解析 Steam libraryfolders.vdf 内容，提取所有库目录路径（已还原 \\ 转义）
std::vector<std::string> ParseLibraryFoldersVdf(std::string_view vdf_content);

/// 解析 Steam appmanifest_<appid>.acf 内容，提取顶层 AppState 中的 "name" 字段
std::optional<std::string> ParseAppManifestName(std::string_view acf_content);

/// 从 Steam 根目录及其 libraryfolders.vdf 指向的所有库中查找并解析游戏名称
std::optional<std::string> ResolveSteamGameNameFromDisk(
    uint32_t app_id,
    const std::filesystem::path& steam_root);

/// 将 UTF-8 字符串转换为 std::filesystem::path（Windows 下使用 UTF-16，安全支持中文路径）
std::filesystem::path Utf8ToPath(std::string_view utf8);

/// 负责监听 Steam 注册表变化与查询当前运行游戏的检测器
class SteamDetector {
public:
    SteamDetector() = default;
    ~SteamDetector();

    SteamDetector(const SteamDetector&) = delete;
    SteamDetector& operator=(const SteamDetector&) = delete;

    /// 从 HKCU\Software\Valve\Steam\SteamPath 读取 Steam 安装目录
    static std::optional<std::filesystem::path> ReadSteamPathFromRegistry();

    /// 查询当前正在运行的 Steam AppID（跳过 ignore_ids；0 表示无有效游戏运行）
    static uint32_t QueryRunningAppIdFromRegistry(const std::unordered_set<uint32_t>& ignore_ids);

    /// 启动后台事件驱动监听线程（使用 RegNotifyChangeKeyValue 零轮询，并支持可选的定时进程唤醒间隔）
    void Start(std::function<void()> on_change_notify, uint32_t poll_interval_ms = 0);

    /// 动态调整定时唤醒间隔（毫秒，0 表示仅事件驱动）
    void SetPollIntervalMs(uint32_t ms);

    /// 停止后台监听线程并释放句柄
    void Stop();

    /// 在主线程中解析指定 AppID 的游戏名称（带内存缓存；prefer_chinese_name 为真时优先读取 appinfo.vdf 原生中文名）
    std::optional<std::string> ResolveGameName(uint32_t app_id, bool prefer_chinese_name = true);

    /// 清空名称缓存（配置重载时调用）
    void ClearCache();

private:
    void ThreadLoop();

    std::function<void()> on_change_notify_;
    void* stop_event_ = nullptr; // HANDLE
    void* reg_event_ = nullptr;  // HANDLE
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> poll_interval_ms_{0};

    std::optional<std::filesystem::path> cached_steam_root_;
    std::unordered_map<uint64_t, std::string> name_cache_;
};

} // namespace ts3steam
