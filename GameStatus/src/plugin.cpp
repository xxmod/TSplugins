#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "teamspeak/public_errors_rare.h"
#include "teamspeak/public_rare_definitions.h"
#include "ts3_functions.h"
#include "plugin.h"

#include "ab_slot.hpp"
#include "config.hpp"
#include "core_updater.hpp"
#include "idle_detector.hpp"
#include "process_detector.hpp"
#include "rules_updater.hpp"
#include "state_controller.hpp"
#include "steam_detector.hpp"

namespace {

constexpr int kPluginApiVersion = 26;
constexpr const char* kPluginVersion = "1.5.3";
constexpr UINT kMsgSteamChanged = WM_APP + 101;
constexpr UINT kMsgInitialSync = WM_APP + 102;
constexpr UINT kMsgRemoteRulesUpdated = WM_APP + 103;
constexpr UINT kMsgCoreUpdateResult = WM_APP + 104;
constexpr UINT_PTR kTimerDebounce = 1;
constexpr wchar_t kMsgWindowClass[] = L"TS3SteamGameStatusMsgWindow";

enum MenuId {
    kMenuToggleEnabled = 1,
    kMenuOpenConfig = 2,
    kMenuReloadConfig = 3,
    kMenuUpdateRules = 4,
    kMenuCheckCoreUpdate = 5,
};

struct TS3Functions g_ts3_functions{};
char* g_plugin_id = nullptr;
HWND g_msg_hwnd = nullptr;
HMODULE g_module_handle = nullptr;
std::filesystem::path g_config_path;
std::filesystem::path g_remote_cache_path;
std::filesystem::path g_last_nick_state_path;

struct UpdateFeedback {
    bool manual = false;
    bool ok = false;
    std::string message;
};

struct CoreUpdateFeedback {
    bool manual = false;
    bool ok = false;
    bool staged = false;
    std::string message;
};

std::mutex g_feedback_mutex;
std::optional<UpdateFeedback> g_pending_feedback;
std::optional<CoreUpdateFeedback> g_pending_core_feedback;

class Ts3ClientBridge final : public ts3steam::IClientBridge {
public:
    uint64_t GetCurrentServerConnectionHandlerID() override {
        if (!g_ts3_functions.getCurrentServerConnectionHandlerID) {
            return 0;
        }
        return g_ts3_functions.getCurrentServerConnectionHandlerID();
    }

    bool IsConnected(uint64_t schid) override {
        if (schid == 0 || !g_ts3_functions.getConnectionStatus) {
            return false;
        }
        int status = STATUS_DISCONNECTED;
        if (g_ts3_functions.getConnectionStatus(schid, &status) != ERROR_ok) {
            return false;
        }
        return status == STATUS_CONNECTION_ESTABLISHED;
    }

    std::optional<std::string> GetSelfNickname(uint64_t schid) override {
        if (schid == 0 || !g_ts3_functions.getClientSelfVariableAsString) {
            return std::nullopt;
        }
        char* raw_nick = nullptr;
        if (g_ts3_functions.getClientSelfVariableAsString(schid, CLIENT_NICKNAME, &raw_nick) != ERROR_ok ||
            !raw_nick) {
            return std::nullopt;
        }
        std::string nick(raw_nick);
        if (g_ts3_functions.freeMemory) {
            g_ts3_functions.freeMemory(raw_nick);
        }
        return nick;
    }

    bool SetSelfNickname(uint64_t schid, const std::string& nickname) override {
        if (schid == 0 || !g_ts3_functions.setClientSelfVariableAsString ||
            !g_ts3_functions.flushClientSelfUpdates) {
            return false;
        }
        if (g_ts3_functions.setClientSelfVariableAsString(
                schid, CLIENT_NICKNAME, nickname.c_str()) != ERROR_ok) {
            return false;
        }
        return g_ts3_functions.flushClientSelfUpdates(schid, nullptr) == ERROR_ok;
    }

    void LogInfo(const std::string& msg) override {
        if (g_ts3_functions.logMessage) {
            g_ts3_functions.logMessage(msg.c_str(), LogLevel_INFO, "SteamGameStatus", 0);
        }
    }

    void LogWarn(const std::string& msg) override {
        if (g_ts3_functions.logMessage) {
            g_ts3_functions.logMessage(msg.c_str(), LogLevel_WARNING, "SteamGameStatus", 0);
        }
    }

    void SavePersistedNickState(const ts3steam::PersistedNickState& state) override {
        if (g_last_nick_state_path.empty()) {
            return;
        }
        const std::string content =
            "base=" + state.base_nickname + "\napplied=" + state.applied_nickname + "\n";
        (void)ts3steam::AtomicWriteBytes(
            g_last_nick_state_path,
            reinterpret_cast<const uint8_t*>(content.data()),
            content.size());
    }

    std::optional<ts3steam::PersistedNickState> LoadPersistedNickState() override {
        std::error_code ec;
        if (g_last_nick_state_path.empty() || !std::filesystem::exists(g_last_nick_state_path, ec)) {
            return std::nullopt;
        }
        std::ifstream ifs(g_last_nick_state_path, std::ios::binary);
        if (!ifs.is_open()) {
            return std::nullopt;
        }
        ts3steam::PersistedNickState parsed;
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("base=", 0) == 0) {
                parsed.base_nickname = line.substr(5);
            } else if (line.rfind("applied=", 0) == 0) {
                parsed.applied_nickname = line.substr(8);
            }
        }
        if (parsed.base_nickname.empty() || parsed.applied_nickname.empty()) {
            return std::nullopt;
        }
        return parsed;
    }

    void ClearPersistedNickState() override {
        if (g_last_nick_state_path.empty()) {
            return;
        }
        std::error_code ec;
        std::filesystem::remove(g_last_nick_state_path, ec);
    }
};

std::unique_ptr<Ts3ClientBridge> g_bridge;
std::unique_ptr<ts3steam::StateController> g_controller;
std::unique_ptr<ts3steam::SteamDetector> g_detector;
std::unique_ptr<ts3steam::RulesUpdater> g_updater;
std::unique_ptr<ts3steam::CoreUpdater> g_core_updater;
std::unique_ptr<ts3steam::SystemIdleMonitor> g_idle_monitor;

std::filesystem::path GetCurrentModulePath() {
    wchar_t path_buf[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(
        g_module_handle, path_buf, static_cast<DWORD>(sizeof(path_buf) / sizeof(path_buf[0])));
    if (len == 0) {
        return {};
    }
    return std::filesystem::path(path_buf);
}

uint32_t ComputeEffectivePollMs(const ts3steam::PluginConfig& cfg) {
    if (cfg.process_poll_ms > 0) {
        return cfg.process_poll_ms;
    }
    if (cfg.idle_away_enabled) {
        return 3000u;
    }
    return 0u;
}

ts3steam::PluginConfig LoadEffectiveConfig() {
    ts3steam::PluginConfig local = ts3steam::LoadOrCreateConfig(g_config_path);
    ts3steam::RemoteRules remote = ts3steam::LoadRemoteRulesFile(g_remote_cache_path);
    return ts3steam::MergeRemoteRules(local, remote);
}

std::optional<ts3steam::ActiveGame> ResolveCurrentActiveGame(
    const ts3steam::PluginConfig& cfg,
    ts3steam::SteamDetector& detector) {
    if (cfg.idle_away_enabled && cfg.idle_away_minutes > 0 && !cfg.idle_away_text.empty() &&
        g_idle_monitor && g_idle_monitor->IsIdleForMinutes(cfg.idle_away_minutes)) {
        return ts3steam::ActiveGame{0, cfg.idle_away_text};
    }

    const uint32_t app_id = ts3steam::SteamDetector::QueryRunningAppIdFromRegistry(cfg.ignore_app_ids);
    if (app_id != 0) {
        auto alias_it = cfg.aliases.find(app_id);
        if (alias_it != cfg.aliases.end() && !alias_it->second.empty()) {
            return ts3steam::ActiveGame{app_id, alias_it->second};
        }

        if (auto disk_name = detector.ResolveGameName(app_id, cfg.prefer_chinese_name)) {
            return ts3steam::ActiveGame{app_id, *disk_name};
        }

        if (cfg.fallback_unknown_app) {
            return ts3steam::ActiveGame{app_id, "Steam#" + std::to_string(app_id)};
        }
    }

    if (cfg.process_poll_ms > 0 && !cfg.process_aliases.empty()) {
        if (auto proc_name = ts3steam::QueryRunningProcessDisplayName(cfg.process_aliases)) {
            return ts3steam::ActiveGame{0, *proc_name};
        }
    }

    return std::nullopt;
}

void SyncSteamStateOnMainThread() {
    if (!g_controller || !g_detector) {
        return;
    }
    const auto game = ResolveCurrentActiveGame(g_controller->Config(), *g_detector);
    g_controller->OnGameDetected(game);
}

void OpenConfigFileInEditor() {
    if (g_config_path.empty()) {
        return;
    }
    // 若用户删除了配置文件，打开前自动重建一份默认模板
    if (!std::filesystem::exists(g_config_path)) {
        (void)ts3steam::LoadOrCreateConfig(g_config_path);
    }
    ShellExecuteW(
        nullptr,
        L"open",
        g_config_path.c_str(),
        nullptr,
        g_config_path.parent_path().c_str(),
        SW_SHOWNORMAL);
}

void ReloadPluginConfig() {
    if (!g_controller || !g_detector || g_config_path.empty()) {
        return;
    }
    ts3steam::PluginConfig new_cfg = LoadEffectiveConfig();
    g_detector->ClearCache();
    g_detector->SetPollIntervalMs(ComputeEffectivePollMs(new_cfg));
    const auto refreshed_game = ResolveCurrentActiveGame(new_cfg, *g_detector);
    g_controller->ReloadConfig(std::move(new_cfg), refreshed_game);
    if (g_bridge) {
        g_bridge->LogInfo("已重新加载 Steam Game Status 配置文件。");
    }
}

void StartRemoteRulesUpdate(bool manual) {
    if (!g_controller || !g_updater || g_remote_cache_path.empty()) {
        return;
    }
    const std::string url = g_controller->Config().rules_url;
    if (url.empty()) {
        if (manual && g_ts3_functions.printMessageToCurrentTab) {
            g_ts3_functions.printMessageToCurrentTab("[SteamGameStatus] 未配置云端 rules_url，已跳过更新。");
        }
        return;
    }

    if (manual && g_ts3_functions.printMessageToCurrentTab) {
        g_ts3_functions.printMessageToCurrentTab("[SteamGameStatus] 正在后台拉取云端规则库...");
    }

    HWND target_hwnd = g_msg_hwnd;
    g_updater->TriggerUpdateAsync(
        url,
        g_remote_cache_path,
        [target_hwnd, manual](bool ok, std::string message) {
            {
                std::lock_guard<std::mutex> lock(g_feedback_mutex);
                g_pending_feedback = UpdateFeedback{manual, ok, std::move(message)};
            }
            if (target_hwnd && IsWindow(target_hwnd)) {
                PostMessageW(target_hwnd, kMsgRemoteRulesUpdated, 0, 0);
            }
        });
}

void StartCoreBinaryUpdate(bool manual) {
    if (!g_controller || !g_core_updater) {
        return;
    }
    const std::string url = g_controller->Config().core_manifest_url;
    if (url.empty()) {
        if (manual && g_ts3_functions.printMessageToCurrentTab) {
            g_ts3_functions.printMessageToCurrentTab("[SteamGameStatus] 未配置插件本体更新地址 (core_manifest_url)，已跳过检查。");
        }
        return;
    }

    if (manual && g_ts3_functions.printMessageToCurrentTab) {
        g_ts3_functions.printMessageToCurrentTab("[SteamGameStatus] 正在检查插件本体新版本...");
    }

    HWND target_hwnd = g_msg_hwnd;
    g_core_updater->TriggerCheckAndStageAsync(
        url,
        kPluginVersion,
        GetCurrentModulePath(),
        [target_hwnd, manual](bool ok, bool staged, std::string message) {
            {
                std::lock_guard<std::mutex> lock(g_feedback_mutex);
                g_pending_core_feedback = CoreUpdateFeedback{manual, ok, staged, std::move(message)};
            }
            if (target_hwnd && IsWindow(target_hwnd)) {
                PostMessageW(target_hwnd, kMsgCoreUpdateResult, 0, 0);
            }
        });
}

LRESULT CALLBACK MsgWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case kMsgSteamChanged: {
            if (!g_controller) {
                return 0;
            }
            const auto& cfg = g_controller->Config();
            const uint32_t eff_poll_ms = ComputeEffectivePollMs(cfg);
            UINT debounce_ms = cfg.debounce_ms;
            if (eff_poll_ms > 0 && debounce_ms >= eff_poll_ms) {
                debounce_ms = eff_poll_ms / 2;
            }
            if (debounce_ms > 0) {
                SetTimer(hwnd, kTimerDebounce, debounce_ms, nullptr);
            } else {
                KillTimer(hwnd, kTimerDebounce);
                SyncSteamStateOnMainThread();
            }
            return 0;
        }
        case kMsgInitialSync: {
            SyncSteamStateOnMainThread();
            return 0;
        }
        case kMsgRemoteRulesUpdated: {
            std::optional<UpdateFeedback> fb;
            {
                std::lock_guard<std::mutex> lock(g_feedback_mutex);
                fb = std::move(g_pending_feedback);
                g_pending_feedback.reset();
            }
            if (!fb.has_value()) {
                return 0;
            }
            if (fb->ok) {
                ReloadPluginConfig();
                if (g_bridge) {
                    g_bridge->LogInfo(fb->message);
                }
            } else if (g_bridge) {
                g_bridge->LogWarn(fb->message);
            }
            if (fb->manual && g_ts3_functions.printMessageToCurrentTab) {
                const std::string line = "[SteamGameStatus] " + fb->message;
                g_ts3_functions.printMessageToCurrentTab(line.c_str());
            }
            return 0;
        }
        case kMsgCoreUpdateResult: {
            std::optional<CoreUpdateFeedback> fb;
            {
                std::lock_guard<std::mutex> lock(g_feedback_mutex);
                fb = std::move(g_pending_core_feedback);
                g_pending_core_feedback.reset();
            }
            if (!fb.has_value()) {
                return 0;
            }
            if (fb->ok) {
                if (g_bridge) {
                    g_bridge->LogInfo(fb->message);
                }
            } else if (g_bridge) {
                g_bridge->LogWarn(fb->message);
            }
            if ((fb->manual || fb->staged) && g_ts3_functions.printMessageToCurrentTab) {
                const std::string line = "[SteamGameStatus] " + fb->message;
                g_ts3_functions.printMessageToCurrentTab(line.c_str());
            }
            return 0;
        }
        case WM_TIMER: {
            if (wParam == kTimerDebounce) {
                KillTimer(hwnd, kTimerDebounce);
                SyncSteamStateOnMainThread();
                return 0;
            }
            break;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool CreateMsgWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MsgWindowProc;
    wc.hInstance = g_module_handle;
    wc.lpszClassName = kMsgWindowClass;

    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    g_msg_hwnd = CreateWindowExW(
        0,
        kMsgWindowClass,
        L"TS3SteamGameStatusMsg",
        0,
        0, 0, 0, 0,
        HWND_MESSAGE,
        nullptr,
        g_module_handle,
        nullptr);
    return g_msg_hwnd != nullptr;
}

void DestroyMsgWindow() {
    if (g_msg_hwnd) {
        KillTimer(g_msg_hwnd, kTimerDebounce);
        DestroyWindow(g_msg_hwnd);
        g_msg_hwnd = nullptr;
    }
    UnregisterClassW(kMsgWindowClass, g_module_handle);
}

struct PluginMenuItem* CreateMenuItem(enum PluginMenuType type, int id, const char* text) {
    auto* item = static_cast<struct PluginMenuItem*>(std::malloc(sizeof(struct PluginMenuItem)));
    if (!item) {
        return nullptr;
    }
    std::memset(item, 0, sizeof(struct PluginMenuItem));
    item->type = type;
    item->id = id;
    strncpy_s(item->text, PLUGIN_MENU_BUFSZ, text, _TRUNCATE);
    item->icon[0] = '\0';
    return item;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    (void)lpReserved;
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_module_handle = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

extern "C" {

const char* ts3plugin_name() {
    return "Steam Game Status";
}

const char* ts3plugin_version() {
    return kPluginVersion;
}

int ts3plugin_apiVersion() {
    return kPluginApiVersion;
}

const char* ts3plugin_author() {
    return "TSplugins";
}

const char* ts3plugin_description() {
    return "Automatically appends the running Steam game name to your active TeamSpeak 3 server nickname.";
}

void ts3plugin_setFunctionPointers(const struct TS3Functions funcs) {
    g_ts3_functions = funcs;
}

int ts3plugin_init() {
    char config_dir_buf[1024]{};
    if (g_ts3_functions.getConfigPath) {
        g_ts3_functions.getConfigPath(config_dir_buf, sizeof(config_dir_buf));
    }

    std::filesystem::path base_cfg_dir = ts3steam::Utf8ToPath(config_dir_buf);
    if (base_cfg_dir.empty()) {
        base_cfg_dir = std::filesystem::temp_directory_path();
    }
    g_config_path = base_cfg_dir / "plugins" / "steam_game_status.ini";
    g_remote_cache_path = base_cfg_dir / "plugins" / "steam_game_status_remote_rules.ini";
    g_last_nick_state_path = base_cfg_dir / "plugins" / "steam_game_status_last_nick.ini";

    ts3steam::PluginConfig cfg = LoadEffectiveConfig();
    const bool auto_update = cfg.auto_update_rules && !cfg.rules_url.empty();
    const bool auto_update_core = cfg.auto_update_core && !cfg.core_manifest_url.empty();

    g_bridge = std::make_unique<Ts3ClientBridge>();
    g_controller = std::make_unique<ts3steam::StateController>(*g_bridge, std::move(cfg));
    g_detector = std::make_unique<ts3steam::SteamDetector>();
    g_updater = std::make_unique<ts3steam::RulesUpdater>();
    g_core_updater = std::make_unique<ts3steam::CoreUpdater>();
    g_idle_monitor = std::make_unique<ts3steam::SystemIdleMonitor>();

    if (!CreateMsgWindow()) {
        g_bridge->LogWarn("创建消息派发窗口失败，插件初始化中止。");
        g_idle_monitor.reset();
        g_core_updater.reset();
        g_updater.reset();
        g_detector.reset();
        g_controller.reset();
        g_bridge.reset();
        return 1;
    }

    const uint32_t poll_ms = ComputeEffectivePollMs(g_controller->Config());
    HWND target_hwnd = g_msg_hwnd;
    g_detector->Start([target_hwnd]() {
        if (target_hwnd && IsWindow(target_hwnd)) {
            PostMessageW(target_hwnd, kMsgSteamChanged, 0, 0);
        }
    }, poll_ms);

    // 启动后异步派发一次初始化同步；若开启云端更新则静默检查规则与本体更新
    PostMessageW(g_msg_hwnd, kMsgInitialSync, 0, 0);
    if (auto_update) {
        StartRemoteRulesUpdate(false);
    }
    if (auto_update_core) {
        StartCoreBinaryUpdate(false);
    }
    g_bridge->LogInfo("Steam Game Status 插件已初始化。");
    return 0;
}

void ts3plugin_shutdown() {
    if (g_core_updater) {
        g_core_updater->Stop();
    }
    if (g_updater) {
        g_updater->Stop();
    }
    if (g_detector) {
        g_detector->Stop();
    }
    if (g_controller) {
        g_controller->RestoreAll();
    }
    DestroyMsgWindow();

    g_idle_monitor.reset();
    g_core_updater.reset();
    g_updater.reset();
    g_detector.reset();
    g_controller.reset();
    g_bridge.reset();

    if (g_plugin_id) {
        std::free(g_plugin_id);
        g_plugin_id = nullptr;
    }
}

int ts3plugin_offersConfigure() {
    return PLUGIN_OFFERS_CONFIGURE_QT_THREAD;
}

void ts3plugin_configure(void* handle, void* qParentWidget) {
    (void)handle;
    (void)qParentWidget;
    OpenConfigFileInEditor();
}

void ts3plugin_registerPluginID(const char* id) {
    if (!id) {
        return;
    }
    if (g_plugin_id) {
        std::free(g_plugin_id);
        g_plugin_id = nullptr;
    }
    const size_t sz = std::strlen(id) + 1;
    g_plugin_id = static_cast<char*>(std::malloc(sz));
    if (g_plugin_id) {
        strcpy_s(g_plugin_id, sz, id);
    }
}

void ts3plugin_freeMemory(void* data) {
    std::free(data);
}

void ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon) {
    if (!menuItems) {
        return;
    }
    constexpr size_t kMenuCount = 5;
    *menuItems = static_cast<struct PluginMenuItem**>(
        std::malloc(sizeof(struct PluginMenuItem*) * (kMenuCount + 1)));
    if (!*menuItems) {
        return;
    }

    (*menuItems)[0] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuToggleEnabled, "启用 / 暂停游戏状态显示");
    (*menuItems)[1] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuOpenConfig, "打开配置文件 (steam_game_status.ini)");
    (*menuItems)[2] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuReloadConfig, "重新加载配置");
    (*menuItems)[3] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuUpdateRules, "立即更新云端规则 (rules.ini)");
    (*menuItems)[4] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuCheckCoreUpdate, "检查插件本体更新 (A/B 槽位)");
    (*menuItems)[5] = nullptr;

    if (menuIcon) {
        *menuIcon = nullptr;
    }
}

void ts3plugin_onMenuItemEvent(
    uint64 serverConnectionHandlerID,
    enum PluginMenuType type,
    int menuItemID,
    uint64 selectedItemID) {
    (void)serverConnectionHandlerID;
    (void)selectedItemID;
    if (type != PLUGIN_MENU_TYPE_GLOBAL) {
        return;
    }

    switch (menuItemID) {
        case kMenuToggleEnabled: {
            if (g_controller) {
                const bool next = !g_controller->IsEnabled();
                g_controller->SetEnabled(next);
                if (g_ts3_functions.printMessageToCurrentTab) {
                    g_ts3_functions.printMessageToCurrentTab(
                        next ? "[SteamGameStatus] 已启用游戏状态显示。"
                             : "[SteamGameStatus] 已暂停游戏状态显示并恢复原昵称。");
                }
            }
            break;
        }
        case kMenuOpenConfig: {
            OpenConfigFileInEditor();
            break;
        }
        case kMenuReloadConfig: {
            ReloadPluginConfig();
            if (g_ts3_functions.printMessageToCurrentTab) {
                g_ts3_functions.printMessageToCurrentTab("[SteamGameStatus] 已重新加载配置。");
            }
            break;
        }
        case kMenuUpdateRules: {
            StartRemoteRulesUpdate(true);
            break;
        }
        case kMenuCheckCoreUpdate: {
            StartCoreBinaryUpdate(true);
            break;
        }
        default:
            break;
    }
}

void ts3plugin_currentServerConnectionChanged(uint64 serverConnectionHandlerID) {
    if (g_controller) {
        g_controller->OnActiveServerChanged(serverConnectionHandlerID);
    }
}

void ts3plugin_onConnectStatusChangeEvent(
    uint64 serverConnectionHandlerID,
    int newStatus,
    unsigned int errorNumber) {
    (void)errorNumber;
    if (!g_controller) {
        return;
    }
    if (newStatus == STATUS_CONNECTION_ESTABLISHED) {
        g_controller->OnConnectStatusChanged(serverConnectionHandlerID, true);
    } else if (newStatus == STATUS_DISCONNECTED) {
        g_controller->OnConnectStatusChanged(serverConnectionHandlerID, false);
    }
}

void ts3plugin_onUpdateClientEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    anyID invokerID,
    const char* invokerName,
    const char* invokerUniqueIdentifier) {
    (void)invokerID;
    (void)invokerName;
    (void)invokerUniqueIdentifier;
    if (!g_controller || !g_bridge || serverConnectionHandlerID == 0 || !g_ts3_functions.getClientID) {
        return;
    }
    anyID my_id = 0;
    if (g_ts3_functions.getClientID(serverConnectionHandlerID, &my_id) != ERROR_ok || clientID != my_id) {
        return;
    }
    if (auto nick = g_bridge->GetSelfNickname(serverConnectionHandlerID)) {
        g_controller->OnSelfNicknameUpdated(serverConnectionHandlerID, *nick);
    }
}

} // extern "C"
