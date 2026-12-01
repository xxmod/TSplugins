#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace ts3steam {

/// 负责在后台检查 manifest.json，下载新版本 core_win64.dll 并写入备用 A/B 槽位
class CoreUpdater {
public:
    CoreUpdater() = default;
    ~CoreUpdater();

    CoreUpdater(const CoreUpdater&) = delete;
    CoreUpdater& operator=(const CoreUpdater&) = delete;

    /// 异步检查更新并将新版本预下载到备用槽位（若已有任务在运行则忽略）
    void TriggerCheckAndStageAsync(
        std::string manifest_url,
        std::string current_version,
        std::filesystem::path current_module_path,
        std::function<void(bool ok, bool staged, std::string message)> on_done);

    /// 取消当前网络请求并等待后台线程退出
    void Stop();

private:
    void CloseActiveHandles();
    bool DownloadBytes(
        const std::string& url,
        size_t max_bytes,
        unsigned long timeout_ms,
        std::string& out_bytes,
        std::string& out_err);
    bool CheckAndStage(
        const std::string& manifest_url,
        const std::string& current_version,
        const std::filesystem::path& current_module_path,
        bool& out_staged,
        std::string& out_msg);

    std::atomic<bool> busy_{false};
    std::atomic<bool> cancelled_{false};
    std::thread worker_;

    std::mutex handle_mutex_;
    void* h_session_ = nullptr; // HINTERNET
    void* h_connect_ = nullptr; // HINTERNET
    void* h_request_ = nullptr; // HINTERNET
};

} // namespace ts3steam
