#include "state_controller.hpp"

#include "nickname_formatter.hpp"

namespace ts3steam {

StateController::StateController(IClientBridge& bridge, PluginConfig config)
    : bridge_(bridge), config_(std::move(config)) {}

void StateController::OnGameDetected(std::optional<ActiveGame> game) {
    current_game_ = std::move(game);

    if (!config_.enabled || !current_game_.has_value()) {
        RestoreManagedServer();
        return;
    }

    const uint64_t active_schid = bridge_.GetCurrentServerConnectionHandlerID();
    if (managed_.has_value() && managed_->schid != active_schid) {
        RestoreManagedServer();
    }
    if (active_schid != 0) {
        ApplyGameToServer(active_schid, *current_game_);
    }
}

void StateController::OnActiveServerChanged(uint64_t new_schid) {
    if (managed_.has_value() && managed_->schid != new_schid) {
        RestoreManagedServer();
    }

    if (config_.enabled && current_game_.has_value() && new_schid != 0) {
        ApplyGameToServer(new_schid, *current_game_);
    }
}

void StateController::OnConnectStatusChanged(uint64_t schid, bool connected) {
    if (!connected) {
        if (managed_.has_value() && managed_->schid == schid) {
            managed_.reset();
        }
        return;
    }

    if (config_.enabled && current_game_.has_value() &&
        schid == bridge_.GetCurrentServerConnectionHandlerID()) {
        ApplyGameToServer(schid, *current_game_);
    }
}

void StateController::OnSelfNicknameUpdated(uint64_t schid, std::string_view new_nick) {
    if (managed_.has_value() && managed_->schid == schid &&
        new_nick != managed_->applied_nickname) {
        managed_->user_overridden = true;
    }
}

void StateController::SetEnabled(bool enabled) {
    if (config_.enabled == enabled) {
        return;
    }
    config_.enabled = enabled;

    if (!config_.enabled) {
        RestoreManagedServer();
        return;
    }

    if (current_game_.has_value()) {
        const uint64_t active_schid = bridge_.GetCurrentServerConnectionHandlerID();
        if (active_schid != 0) {
            ApplyGameToServer(active_schid, *current_game_);
        }
    }
}

void StateController::ReloadConfig(
    PluginConfig new_config,
    std::optional<ActiveGame> refreshed_game) {
    config_ = std::move(new_config);
    current_game_ = std::move(refreshed_game);

    if (!config_.enabled || !current_game_.has_value()) {
        RestoreManagedServer();
        return;
    }

    const uint64_t active_schid = bridge_.GetCurrentServerConnectionHandlerID();
    if (managed_.has_value() && managed_->schid != active_schid) {
        RestoreManagedServer();
    }
    if (active_schid != 0) {
        ApplyGameToServer(active_schid, *current_game_);
    }
}

void StateController::RestoreAll() {
    RestoreManagedServer();
}

void StateController::ApplyGameToServer(uint64_t schid, const ActiveGame& game) {
    if (schid == 0 || !bridge_.IsConnected(schid)) {
        return;
    }

    const std::optional<std::string> current_nick_opt = bridge_.GetSelfNickname(schid);
    if (!current_nick_opt.has_value()) {
        return;
    }
    const std::string& current_nick = *current_nick_opt;

    std::string base_nick;
    if (managed_.has_value() && managed_->schid == schid) {
        if (managed_->user_overridden || current_nick != managed_->applied_nickname) {
            managed_->user_overridden = true;
            return;
        }
        base_nick = managed_->base_nickname;
    } else {
        base_nick = current_nick;
    }

    const std::optional<std::string> target_opt = FormatGameNickname(
        base_nick,
        game.display_name,
        config_.separator,
        config_.max_length,
        config_.truncate_ellipsis);

    if (!target_opt.has_value()) {
        if (managed_.has_value() && managed_->schid == schid) {
            RestoreManagedServer();
        } else {
            bridge_.LogWarn("原昵称过长，无可用空间附加游戏名，已保持原昵称不变。");
        }
        return;
    }

    const std::string& target = *target_opt;
    if (target == current_nick) {
        managed_ = ManagedServerState{schid, std::move(base_nick), target, false};
        return;
    }

    if (bridge_.SetSelfNickname(schid, target)) {
        managed_ = ManagedServerState{schid, std::move(base_nick), target, false};
    } else {
        bridge_.LogWarn("修改 TS3 客户端昵称失败。");
    }
}

void StateController::RestoreManagedServer() {
    if (!managed_.has_value()) {
        return;
    }

    const ManagedServerState state = std::move(*managed_);
    managed_.reset();

    if (state.user_overridden || !bridge_.IsConnected(state.schid)) {
        return;
    }

    const std::optional<std::string> current_nick = bridge_.GetSelfNickname(state.schid);
    if (!current_nick.has_value()) {
        return;
    }

    if (*current_nick == state.applied_nickname && *current_nick != state.base_nickname) {
        if (!bridge_.SetSelfNickname(state.schid, state.base_nickname)) {
            bridge_.LogWarn("恢复 TS3 原昵称失败。");
        }
    }
}

} // namespace ts3steam
