#include "state_controller.hpp"

#include "nickname_formatter.hpp"

namespace ts3steam {

namespace {

bool IsAllAsciiDigits(std::string_view sv) {
    if (sv.empty()) {
        return false;
    }
    for (unsigned char c : sv) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

/// 检查 current_nick 是否与先前插件写入的 applied_nick 一致，
/// 或是在断线重连防重名时被服务端/客户端追加了数字后缀（例如 "[CS2]张三1"）。
std::optional<std::string> MatchAppliedWithOptionalDigits(
    std::string_view current_nick,
    std::string_view applied_nick,
    std::string_view base_nick) {
    if (applied_nick.empty() || base_nick.empty()) {
        return std::nullopt;
    }
    if (current_nick == applied_nick) {
        return std::string(base_nick);
    }
    if (current_nick.size() > applied_nick.size() &&
        current_nick.substr(0, applied_nick.size()) == applied_nick) {
        const std::string_view suffix = current_nick.substr(applied_nick.size());
        if (IsAllAsciiDigits(suffix)) {
            return std::string(base_nick) + std::string(suffix);
        }
    }
    return std::nullopt;
}

} // namespace

StateController::StateController(IClientBridge& bridge, PluginConfig config)
    : bridge_(bridge), config_(std::move(config)) {}

void StateController::OnGameDetected(std::optional<ActiveGame> game) {
    current_game_ = std::move(game);

    if (!config_.enabled || !current_game_.has_value()) {
        const bool had_managed = managed_.has_value();
        RestoreManagedServer();
        if (!had_managed) {
            TryRestoreStaleNickname(bridge_.GetCurrentServerConnectionHandlerID());
        }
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

    if (new_schid == 0) {
        return;
    }

    if (config_.enabled && current_game_.has_value()) {
        ApplyGameToServer(new_schid, *current_game_);
    } else {
        TryRestoreStaleNickname(new_schid);
    }
}

void StateController::OnConnectStatusChanged(uint64_t schid, bool connected) {
    if (!connected) {
        if (managed_.has_value() && managed_->schid == schid) {
            if (!managed_->user_overridden) {
                disconnected_cache_[schid] = *managed_;
            } else {
                disconnected_cache_.erase(schid);
            }
            managed_.reset();
        }
        return;
    }

    if (schid != bridge_.GetCurrentServerConnectionHandlerID()) {
        return;
    }

    if (config_.enabled && current_game_.has_value()) {
        ApplyGameToServer(schid, *current_game_);
    } else {
        TryRestoreStaleNickname(schid);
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
        const bool had_managed = managed_.has_value();
        RestoreManagedServer();
        if (!had_managed) {
            TryRestoreStaleNickname(bridge_.GetCurrentServerConnectionHandlerID());
        }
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
        const bool had_managed = managed_.has_value();
        RestoreManagedServer();
        if (!had_managed) {
            TryRestoreStaleNickname(bridge_.GetCurrentServerConnectionHandlerID());
        }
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

std::optional<std::string> StateController::TryRecoverBaseNickname(
    uint64_t schid,
    std::string_view current_nick,
    bool& recovered_from_state) {
    recovered_from_state = false;

    const auto cache_it = disconnected_cache_.find(schid);
    if (cache_it != disconnected_cache_.end()) {
        if (auto matched = MatchAppliedWithOptionalDigits(
                current_nick, cache_it->second.applied_nickname, cache_it->second.base_nickname)) {
            disconnected_cache_.erase(cache_it);
            recovered_from_state = true;
            return matched;
        }
        disconnected_cache_.erase(cache_it);
    }

    if (const auto persisted = bridge_.LoadPersistedNickState()) {
        if (auto matched = MatchAppliedWithOptionalDigits(
                current_nick, persisted->applied_nickname, persisted->base_nickname)) {
            recovered_from_state = true;
            return matched;
        }
    }

    return std::nullopt;
}

void StateController::TryRestoreStaleNickname(uint64_t schid) {
    if (schid == 0 || !bridge_.IsConnected(schid)) {
        return;
    }
    const std::optional<std::string> current_nick_opt = bridge_.GetSelfNickname(schid);
    if (!current_nick_opt.has_value()) {
        return;
    }
    const std::string& current_nick = *current_nick_opt;

    std::optional<PersistedNickState> candidate;
    const auto cache_it = disconnected_cache_.find(schid);
    if (cache_it != disconnected_cache_.end()) {
        candidate = PersistedNickState{
            cache_it->second.base_nickname, cache_it->second.applied_nickname};
        disconnected_cache_.erase(cache_it);
    } else {
        candidate = bridge_.LoadPersistedNickState();
    }

    if (!candidate.has_value()) {
        return;
    }

    const auto matched = MatchAppliedWithOptionalDigits(
        current_nick, candidate->applied_nickname, candidate->base_nickname);
    if (!matched.has_value()) {
        return;
    }

    bool restored = false;
    if (current_nick == candidate->applied_nickname) {
        restored = bridge_.SetSelfNickname(schid, candidate->base_nickname);
    } else {
        // 先尝试恢复原始无数字后缀昵称；若仍冲突再保留重连后缀恢复
        restored = bridge_.SetSelfNickname(schid, candidate->base_nickname);
        if (!restored && *matched != candidate->base_nickname) {
            restored = bridge_.SetSelfNickname(schid, *matched);
        }
    }

    if (restored) {
        bridge_.ClearPersistedNickState();
    } else {
        bridge_.LogWarn("重连后恢复 TS3 原昵称失败。");
    }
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
        bool recovered_from_state = false;
        if (auto recovered = TryRecoverBaseNickname(schid, current_nick, recovered_from_state)) {
            base_nick = std::move(*recovered);
        } else {
            base_nick = current_nick;
        }
        // 幂等兜底：即使在无缓存/无落盘或已被叠写的情况下，也先剥离当前游戏的重复标签
        base_nick = StripFormattedGameTag(base_nick, game.display_name, config_.format);
    }

    const std::optional<std::string> target_opt = FormatGameNickname(
        base_nick,
        game.display_name,
        config_.format,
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
        bridge_.SavePersistedNickState(
            PersistedNickState{managed_->base_nickname, managed_->applied_nickname});
        return;
    }

    if (bridge_.SetSelfNickname(schid, target)) {
        managed_ = ManagedServerState{schid, std::move(base_nick), target, false};
        bridge_.SavePersistedNickState(
            PersistedNickState{managed_->base_nickname, managed_->applied_nickname});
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
    disconnected_cache_.erase(state.schid);

    if (state.user_overridden) {
        bridge_.ClearPersistedNickState();
        return;
    }

    if (!bridge_.IsConnected(state.schid)) {
        return;
    }

    const std::optional<std::string> current_nick = bridge_.GetSelfNickname(state.schid);
    if (!current_nick.has_value()) {
        return;
    }

    if (*current_nick == state.applied_nickname && *current_nick != state.base_nickname) {
        if (bridge_.SetSelfNickname(state.schid, state.base_nickname)) {
            bridge_.ClearPersistedNickState();
        } else {
            bridge_.LogWarn("恢复 TS3 原昵称失败。");
        }
    } else if (*current_nick == state.base_nickname) {
        bridge_.ClearPersistedNickState();
    }
}

} // namespace ts3steam
