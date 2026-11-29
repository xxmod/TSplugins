#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace ts3steam {

/// 负责在后台线程通过 WinHTTP 异步拉取并校验云端 rules.ini
class RulesUpdater {
public:
    RulesUpdater() = default;
    ~RulesUpdater();

    RulesUpdater(const RulesUpdater&) = delete;
    RulesUpdater& operator=(const RulesUpdater&) = delete;

    /// 异步拉取云端规则库并校验后写入 cache_path（若已有任务在运行则忽略）
    void TriggerUpdateAsync(
        std::string url,
        std::filesystem::path cache_path,
        std::function<void(bool ok, std::string message)> on_done);

    /// 取消当前请求并等待后台线程安全退出
    void Stop();

private:
    void CloseActiveHandles();
    bool DownloadAndSave(const std::string& url, const std::filesystem::path& cache_path, std::string& out_msg);

    std::atomic<bool> busy_{false};
    std::atomic<bool> cancelled_{false};
    std::thread worker_;

    std::mutex handle_mutex_;
    void* h_session_ = nullptr; // HINTERNET
    void* h_connect_ = nullptr; // HINTERNET
    void* h_request_ = nullptr; // HINTERNET
};

} // namespace ts3steam
