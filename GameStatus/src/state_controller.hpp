#pragma once

#include "config.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ts3steam {

struct ActiveGame {
    uint32_t app_id = 0;
    std::string display_name;
};

struct ManagedServerState {
    uint64_t schid = 0;
    std::string base_nickname;
    std::string applied_nickname;
    bool user_overridden = false;
};

struct PersistedNickState {
    std::string base_nickname;
    std::string applied_nickname;
};

/// 与 TeamSpeak 3 客户端交互的抽象桥接接口（便于 Mock 单元测试）
struct IClientBridge {
    virtual ~IClientBridge() = default;
    virtual uint64_t GetCurrentServerConnectionHandlerID() = 0;
    virtual bool IsConnected(uint64_t schid) = 0;
    virtual std::optional<std::string> GetSelfNickname(uint64_t schid) = 0;
    virtual bool SetSelfNickname(uint64_t schid, const std::string& nickname) = 0;
    virtual void LogInfo(const std::string& msg) = 0;
    virtual void LogWarn(const std::string& msg) = 0;

    virtual void SavePersistedNickState(const PersistedNickState& state) { (void)state; }
    virtual std::optional<PersistedNickState> LoadPersistedNickState() { return std::nullopt; }
    virtual void ClearPersistedNickState() {}
};

/// 插件核心状态机（全部方法假定在 TS3 主线程中调用）
class StateController {
public:
    StateController(IClientBridge& bridge, PluginConfig config);

    void OnGameDetected(std::optional<ActiveGame> game);
    void OnActiveServerChanged(uint64_t new_schid);
    void OnConnectStatusChanged(uint64_t schid, bool connected);
    void OnSelfNicknameUpdated(uint64_t schid, std::string_view new_nick);

    void SetEnabled(bool enabled);
    bool IsEnabled() const { return config_.enabled; }

    void ReloadConfig(PluginConfig new_config, std::optional<ActiveGame> refreshed_game);
    void RestoreAll();

    const PluginConfig& Config() const { return config_; }
    const std::optional<ActiveGame>& CurrentGame() const { return current_game_; }
    const std::optional<ManagedServerState>& ManagedState() const { return managed_; }

private:
    std::optional<std::string> TryRecoverBaseNickname(
        uint64_t schid,
        std::string_view current_nick,
        bool& recovered_from_state);
    void TryRestoreStaleNickname(uint64_t schid);
    void ApplyGameToServer(uint64_t schid, const ActiveGame& game);
    void RestoreManagedServer();

    IClientBridge& bridge_;
    PluginConfig config_;
    std::optional<ActiveGame> current_game_;
    std::optional<ManagedServerState> managed_;
    std::unordered_map<uint64_t, ManagedServerState> disconnected_cache_;
};

} // namespace ts3steam
