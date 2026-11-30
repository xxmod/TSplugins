#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "teamspeak/public_rare_definitions.h"
#include "ts3_functions.h"
#include "plugin.h"

#include "config.hpp"
#include "denoiser_engine.hpp"
#include "denoiser_manager.hpp"

namespace {

constexpr int kPluginApiVersion = 26;

enum MenuId {
    kMenuClientToggle = 1,
    kMenuClientLight = 2,
    kMenuClientStandard = 3,
    kMenuClientStrong = 4,
    kMenuClientToggleHighpass = 5,
    kMenuClientRemove = 6,

    kMenuGlobalToggle = 101,
    kMenuGlobalCaptureToggle = 102,
    kMenuGlobalCaptureLight = 103,
    kMenuGlobalCaptureStandard = 104,
    kMenuGlobalCaptureStrong = 105,
    kMenuGlobalCaptureToggleHighpass = 106,
    kMenuGlobalOpenConfig = 107,
    kMenuGlobalReloadConfig = 108,
};

enum class CaptureMenuAction {
    Toggle,
    Light,
    Standard,
    Strong,
    ToggleHighpass,
    Remove,
};

struct TS3Functions g_ts3_functions{};
char* g_plugin_id = nullptr;
std::filesystem::path g_config_path;
std::shared_ptr<ts3denoise::DeepFilterNetFactory> g_factory;
std::unique_ptr<ts3denoise::DenoiserManager> g_manager;
std::atomic<bool> g_shutting_down{false};
std::atomic<bool> g_native_denoise_warned{false};
std::thread g_warmup_thread;

uint64_t NowSteadyMs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void LogInfo(const std::string& msg) {
    if (g_ts3_functions.logMessage) {
        g_ts3_functions.logMessage(msg.c_str(), LogLevel_INFO, "UserDenoiser", 0);
    }
}

void LogWarn(const std::string& msg) {
    if (g_ts3_functions.logMessage) {
        g_ts3_functions.logMessage(msg.c_str(), LogLevel_WARNING, "UserDenoiser", 0);
    }
}

void PrintCurrentTab(const std::string& msg) {
    if (g_ts3_functions.printMessageToCurrentTab) {
        g_ts3_functions.printMessageToCurrentTab(msg.c_str());
    }
}

bool QueryClientMeta(
    uint64_t schid,
    anyID client_id,
    std::string& out_uid,
    std::string& out_nick,
    bool& out_is_self) {
    out_uid.clear();
    out_nick.clear();
    out_is_self = false;

    if (schid == 0 || client_id == 0) {
        return false;
    }

    if (g_ts3_functions.getClientID) {
        anyID my_id = 0;
        if (g_ts3_functions.getClientID(schid, &my_id) == ERROR_ok && my_id == client_id) {
            out_is_self = true;
        }
    }

    if (g_ts3_functions.getClientVariableAsString) {
        char* raw_uid = nullptr;
        if (g_ts3_functions.getClientVariableAsString(
                schid, client_id, CLIENT_UNIQUE_IDENTIFIER, &raw_uid) == ERROR_ok &&
            raw_uid) {
            out_uid = raw_uid;
            if (g_ts3_functions.freeMemory) {
                g_ts3_functions.freeMemory(raw_uid);
            }
        }

        char* raw_nick = nullptr;
        if (g_ts3_functions.getClientVariableAsString(
                schid, client_id, CLIENT_NICKNAME, &raw_nick) == ERROR_ok &&
            raw_nick) {
            out_nick = raw_nick;
            if (g_ts3_functions.freeMemory) {
                g_ts3_functions.freeMemory(raw_nick);
            }
        }
    }

    if (out_nick.empty() && g_ts3_functions.getClientDisplayName) {
        char buf[256]{};
        if (g_ts3_functions.getClientDisplayName(schid, client_id, buf, sizeof(buf)) == ERROR_ok) {
            out_nick = buf;
        }
    }

    return !out_uid.empty();
}

void SyncServerClients(uint64_t schid) {
    if (!g_manager || schid == 0 || !g_ts3_functions.getConnectionStatus ||
        !g_ts3_functions.getClientList) {
        return;
    }

    int status = STATUS_DISCONNECTED;
    if (g_ts3_functions.getConnectionStatus(schid, &status) != ERROR_ok ||
        status != STATUS_CONNECTION_ESTABLISHED) {
        return;
    }

    anyID my_id = 0;
    if (g_ts3_functions.getClientID) {
        g_ts3_functions.getClientID(schid, &my_id);
    }

    anyID* clients = nullptr;
    if (g_ts3_functions.getClientList(schid, &clients) != ERROR_ok || !clients) {
        return;
    }

    for (size_t i = 0; clients[i] != 0; ++i) {
        const anyID cid = clients[i];
        if (cid == my_id) {
            continue;
        }
        std::string uid;
        std::string nick;
        bool is_self = false;
        if (QueryClientMeta(schid, cid, uid, nick, is_self) && !is_self) {
            g_manager->RegisterOrUpdateClient(schid, cid, uid, nick);
        }
    }

    if (g_ts3_functions.freeMemory) {
        g_ts3_functions.freeMemory(clients);
    }
}

void SyncAllServers() {
    if (!g_ts3_functions.getServerConnectionHandlerList) {
        return;
    }
    uint64* servers = nullptr;
    if (g_ts3_functions.getServerConnectionHandlerList(&servers) != ERROR_ok || !servers) {
        return;
    }
    for (size_t i = 0; servers[i] != 0; ++i) {
        SyncServerClients(servers[i]);
    }
    if (g_ts3_functions.freeMemory) {
        g_ts3_functions.freeMemory(servers);
    }
}

void OpenConfigFileInEditor() {
    if (g_config_path.empty()) {
        return;
    }
    ts3denoise::PluginConfig cfg = g_manager ? g_manager->GetConfigCopy() : ts3denoise::PluginConfig{};
    ts3denoise::EnsureConfigFileExists(g_config_path, cfg);
    ShellExecuteW(nullptr, L"open", g_config_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

struct PluginMenuItem* CreateMenuItem(enum PluginMenuType type, int id, const char* text) {
    auto* item = static_cast<struct PluginMenuItem*>(std::malloc(sizeof(struct PluginMenuItem)));
    if (!item) {
        return nullptr;
    }
    item->type = type;
    item->id = id;
    strncpy_s(item->text, PLUGIN_MENU_BUFSZ, text, _TRUNCATE);
    item->icon[0] = '\0';
    return item;
}

void RefreshClientInfoPanel(uint64_t schid, anyID client_id) {
    if (g_ts3_functions.requestInfoUpdate && schid != 0 && client_id != 0) {
        g_ts3_functions.requestInfoUpdate(schid, PLUGIN_CLIENT, client_id);
    }
}

void WarnIfNativeDenoiseEnabled(uint64_t schid) {
    if (!g_manager || !g_ts3_functions.getPreProcessorConfigValue) {
        return;
    }
    const auto cfg = g_manager->GetConfigCopy();
    if (!cfg.global_enabled || !cfg.capture.enabled) {
        return;
    }
    if (schid == 0 && g_ts3_functions.getCurrentServerConnectionHandlerID) {
        schid = g_ts3_functions.getCurrentServerConnectionHandlerID();
    }
    if (schid == 0) {
        return;
    }

    char* raw_val = nullptr;
    const unsigned int rc =
        g_ts3_functions.getPreProcessorConfigValue(schid, "denoise", &raw_val);
    if (rc != ERROR_ok || !raw_val) {
        return;
    }
    std::string val(raw_val);
    if (g_ts3_functions.freeMemory) {
        g_ts3_functions.freeMemory(raw_val);
    }

    for (char& c : val) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    const bool native_on = (val == "true" || val == "1");
    if (native_on) {
        if (!g_native_denoise_warned.exchange(true, std::memory_order_relaxed)) {
            PrintCurrentTab(
                "[UserDenoiser] 检测到 TS3 原生「消除背景噪音」已开启，建议在 TS3「设置 -> 选项 -> 捕捉」中关闭它，避免双重降噪影响人声音质。");
            LogInfo("检测到 TS3 原生背景降噪 (denoise) 已开启，已提示用户关闭以避免双重处理。");
        }
    } else {
        g_native_denoise_warned.store(false, std::memory_order_relaxed);
    }
}

void HandleCaptureMenuAction(CaptureMenuAction action, uint64_t schid) {
    if (!g_manager) {
        return;
    }
    switch (action) {
        case CaptureMenuAction::Toggle: {
            bool enabled = false;
            std::string err;
            if (g_manager->ToggleCaptureEnabled(&enabled, &err)) {
                auto cfg = g_manager->GetConfigCopy();
                const std::string strength = ts3denoise::StrengthLabel(cfg.capture.atten_lim_db);
                PrintCurrentTab(
                    enabled ? ("[UserDenoiser] 已开启本地麦克风输入降噪 [" + strength + "]。")
                            : "[UserDenoiser] 已关闭本地麦克风输入降噪。");
            } else {
                PrintCurrentTab("[UserDenoiser] 切换麦克风降噪失败：" + err);
            }
            break;
        }
        case CaptureMenuAction::Light:
        case CaptureMenuAction::Standard:
        case CaptureMenuAction::Strong: {
            const float db = (action == CaptureMenuAction::Light)
                                 ? 15.0f
                                 : (action == CaptureMenuAction::Standard ? 25.0f : 100.0f);
            std::string err;
            if (g_manager->SetCaptureAttenLim(db, &err)) {
                PrintCurrentTab(
                    "[UserDenoiser] 已设置本地麦克风降噪强度：" +
                    ts3denoise::StrengthLabel(db) + "（已开启）。");
            } else {
                PrintCurrentTab("[UserDenoiser] 设置麦克风降噪强度失败：" + err);
            }
            break;
        }
        case CaptureMenuAction::ToggleHighpass: {
            bool hp = true;
            std::string err;
            if (g_manager->ToggleCaptureHighpass(&hp, &err)) {
                PrintCurrentTab(
                    std::string("[UserDenoiser] 本地麦克风 80Hz 低切滤波：") +
                    (hp ? "已开启。" : "已关闭。"));
            } else {
                PrintCurrentTab("[UserDenoiser] 切换麦克风低切失败：" + err);
            }
            break;
        }
        case CaptureMenuAction::Remove: {
            PrintCurrentTab("[UserDenoiser] 本地麦克风使用固定配置项，请通过「开启 / 关闭」进行切换。");
            break;
        }
    }

    g_manager->EnsureStereoEnginesIfNeeded();
    if (schid != 0 && g_ts3_functions.getClientID) {
        anyID my_id = 0;
        if (g_ts3_functions.getClientID(schid, &my_id) == ERROR_ok && my_id != 0) {
            RefreshClientInfoPanel(schid, my_id);
        }
    }
    WarnIfNativeDenoiseEnabled(schid);
}

} // namespace

extern "C" {

const char* ts3plugin_name() {
    return "User Denoiser (DeepFilterNet3)";
}

const char* ts3plugin_version() {
    return "1.0.0";
}

int ts3plugin_apiVersion() {
    return kPluginApiVersion;
}

const char* ts3plugin_author() {
    return "TSplugins";
}

const char* ts3plugin_description() {
    return "Per-user remote voice & local microphone real-time AI noise suppression for TeamSpeak 3 powered by DeepFilterNet 3.";
}

void ts3plugin_setFunctionPointers(const struct TS3Functions funcs) {
    g_ts3_functions = funcs;
}

int ts3plugin_init() {
    g_shutting_down.store(false, std::memory_order_release);
    g_native_denoise_warned.store(false, std::memory_order_relaxed);

    char config_dir_buf[1024]{};
    if (g_ts3_functions.getConfigPath) {
        g_ts3_functions.getConfigPath(config_dir_buf, sizeof(config_dir_buf));
    }
    std::filesystem::path base_cfg_dir = ts3denoise::Utf8ToPath(config_dir_buf);
    if (base_cfg_dir.empty()) {
        base_cfg_dir = std::filesystem::temp_directory_path();
    }
    g_config_path = base_cfg_dir / "plugins" / "user_denoiser.json";

    bool loaded_ok = false;
    ts3denoise::PluginConfig cfg = ts3denoise::LoadConfig(g_config_path, &loaded_ok);
    if (!loaded_ok) {
        std::error_code ec;
        if (std::filesystem::exists(g_config_path, ec)) {
            LogWarn("配置文件 user_denoiser.json 解析失败，已回退默认配置（未覆盖原文件）。");
        } else {
            ts3denoise::EnsureConfigFileExists(g_config_path, cfg);
        }
    }

    g_factory = std::make_shared<ts3denoise::DeepFilterNetFactory>();
    g_manager = std::make_unique<ts3denoise::DenoiserManager>(
        g_factory, g_config_path, std::move(cfg));

    SyncAllServers();
    WarnIfNativeDenoiseEnabled(0);

    g_warmup_thread = std::thread([]() {
        std::string err;
        if (!g_factory->Warmup(&err)) {
            if (!g_shutting_down.load(std::memory_order_acquire)) {
                LogWarn("DeepFilterNet 3 模型初始化失败：" + err);
            }
            return;
        }
        if (g_shutting_down.load(std::memory_order_acquire) || !g_manager) {
            return;
        }
        g_manager->SetModelReady();
        LogInfo("DeepFilterNet 3 单人降噪引擎已就绪。");
    });

    LogInfo("User Denoiser 插件已加载，正在后台预热 DeepFilterNet 3 模型...");
    return 0;
}

void ts3plugin_shutdown() {
    g_shutting_down.store(true, std::memory_order_release);
    if (g_warmup_thread.joinable()) {
        g_warmup_thread.join();
    }
    if (g_manager) {
        g_manager->ClearAll();
        g_manager.reset();
    }
    g_factory.reset();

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

int ts3plugin_requestAutoload() {
    return 1;
}

const char* ts3plugin_infoTitle() {
    return "单人降噪";
}

void ts3plugin_infoData(
    uint64 serverConnectionHandlerID,
    uint64 id,
    enum PluginItemType type,
    char** data) {
    if (!data) {
        return;
    }
    *data = nullptr;
    if (type != PLUGIN_CLIENT || !g_manager || serverConnectionHandlerID == 0 || id == 0) {
        return;
    }

    const anyID client_id = static_cast<anyID>(id);
    if (g_ts3_functions.getClientID) {
        anyID my_id = 0;
        if (g_ts3_functions.getClientID(serverConnectionHandlerID, &my_id) == ERROR_ok &&
            my_id == client_id) {
            const std::string self_text = g_manager->FormatSelfInfoBBCode();
            const size_t sz = self_text.size() + 1;
            char* out = static_cast<char*>(std::malloc(sz));
            if (out) {
                std::memcpy(out, self_text.c_str(), sz);
                *data = out;
            }
            return;
        }
    }

    std::string uid;
    if (auto cached = g_manager->GetClientUid(serverConnectionHandlerID, client_id)) {
        uid = *cached;
    } else {
        std::string nick;
        bool is_self = false;
        if (!QueryClientMeta(serverConnectionHandlerID, client_id, uid, nick, is_self) || is_self) {
            return;
        }
        g_manager->RegisterOrUpdateClient(serverConnectionHandlerID, client_id, uid, nick);
    }

    const std::string text = g_manager->FormatClientInfoBBCode(uid);
    const size_t sz = text.size() + 1;
    char* out = static_cast<char*>(std::malloc(sz));
    if (out) {
        std::memcpy(out, text.c_str(), sz);
        *data = out;
    }
}

void ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon) {
    if (!menuItems) {
        return;
    }
    constexpr size_t kMenuCount = 14;
    *menuItems = static_cast<struct PluginMenuItem**>(
        std::malloc(sizeof(struct PluginMenuItem*) * (kMenuCount + 1)));
    if (!*menuItems) {
        return;
    }

    size_t idx = 0;
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_CLIENT, kMenuClientToggle, "开启 / 关闭降噪");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_CLIENT, kMenuClientLight, "降噪强度：轻度 (15 dB)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_CLIENT, kMenuClientStandard, "降噪强度：标准 (25 dB)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_CLIENT, kMenuClientStrong, "降噪强度：强力 (无限制)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_CLIENT, kMenuClientToggleHighpass, "切换 80Hz 低切滤波");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_CLIENT, kMenuClientRemove, "移除该用户降噪规则");

    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalToggle, "全局启用 / 暂停全部降噪");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalCaptureToggle, "开启 / 关闭本地麦克风降噪");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalCaptureLight, "麦克风降噪强度：轻度 (15 dB)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalCaptureStandard, "麦克风降噪强度：标准 (25 dB)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalCaptureStrong, "麦克风降噪强度：强力 (无限制)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalCaptureToggleHighpass, "切换麦克风 80Hz 低切滤波");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalOpenConfig, "打开配置文件 (user_denoiser.json)");
    (*menuItems)[idx++] = CreateMenuItem(
        PLUGIN_MENU_TYPE_GLOBAL, kMenuGlobalReloadConfig, "重新加载配置文件");
    (*menuItems)[idx] = nullptr;

    if (menuIcon) {
        *menuIcon = nullptr;
    }
}

void ts3plugin_onMenuItemEvent(
    uint64 serverConnectionHandlerID,
    enum PluginMenuType type,
    int menuItemID,
    uint64 selectedItemID) {
    if (!g_manager) {
        return;
    }

    if (type == PLUGIN_MENU_TYPE_GLOBAL) {
        uint64_t active_schid = serverConnectionHandlerID;
        if (active_schid == 0 && g_ts3_functions.getCurrentServerConnectionHandlerID) {
            active_schid = g_ts3_functions.getCurrentServerConnectionHandlerID();
        }
        switch (menuItemID) {
            case kMenuGlobalToggle: {
                bool enabled = false;
                g_manager->ToggleGlobalEnabled(&enabled);
                PrintCurrentTab(
                    enabled ? "[UserDenoiser] 已全局启用全部降噪。"
                            : "[UserDenoiser] 已全局暂停全部降噪。");
                if (enabled) {
                    WarnIfNativeDenoiseEnabled(active_schid);
                }
                break;
            }
            case kMenuGlobalCaptureToggle:
                HandleCaptureMenuAction(CaptureMenuAction::Toggle, active_schid);
                break;
            case kMenuGlobalCaptureLight:
                HandleCaptureMenuAction(CaptureMenuAction::Light, active_schid);
                break;
            case kMenuGlobalCaptureStandard:
                HandleCaptureMenuAction(CaptureMenuAction::Standard, active_schid);
                break;
            case kMenuGlobalCaptureStrong:
                HandleCaptureMenuAction(CaptureMenuAction::Strong, active_schid);
                break;
            case kMenuGlobalCaptureToggleHighpass:
                HandleCaptureMenuAction(CaptureMenuAction::ToggleHighpass, active_schid);
                break;
            case kMenuGlobalOpenConfig: {
                OpenConfigFileInEditor();
                break;
            }
            case kMenuGlobalReloadConfig: {
                bool ok = false;
                auto cfg = ts3denoise::LoadConfig(g_config_path, &ok);
                if (!ok) {
                    PrintCurrentTab("[UserDenoiser] 配置文件解析失败，请检查 user_denoiser.json 语法。");
                    break;
                }
                g_manager->ReloadConfig(std::move(cfg));
                SyncAllServers();
                PrintCurrentTab("[UserDenoiser] 已重新加载 user_denoiser.json 配置。");
                WarnIfNativeDenoiseEnabled(active_schid);
                break;
            }
            default:
                break;
        }
        return;
    }

    if (type != PLUGIN_MENU_TYPE_CLIENT) {
        return;
    }

    const anyID client_id = static_cast<anyID>(selectedItemID);
    std::string uid;
    std::string nick;
    bool is_self = false;
    const bool has_uid = QueryClientMeta(serverConnectionHandlerID, client_id, uid, nick, is_self);

    if (is_self) {
        switch (menuItemID) {
            case kMenuClientToggle:
                HandleCaptureMenuAction(CaptureMenuAction::Toggle, serverConnectionHandlerID);
                break;
            case kMenuClientLight:
                HandleCaptureMenuAction(CaptureMenuAction::Light, serverConnectionHandlerID);
                break;
            case kMenuClientStandard:
                HandleCaptureMenuAction(CaptureMenuAction::Standard, serverConnectionHandlerID);
                break;
            case kMenuClientStrong:
                HandleCaptureMenuAction(CaptureMenuAction::Strong, serverConnectionHandlerID);
                break;
            case kMenuClientToggleHighpass:
                HandleCaptureMenuAction(CaptureMenuAction::ToggleHighpass, serverConnectionHandlerID);
                break;
            case kMenuClientRemove:
                HandleCaptureMenuAction(CaptureMenuAction::Remove, serverConnectionHandlerID);
                break;
            default:
                break;
        }
        return;
    }
    if (!has_uid) {
        PrintCurrentTab("[UserDenoiser] 无法获取该用户的 UID，请确认连接状态正常。");
        return;
    }

    g_manager->RegisterOrUpdateClient(serverConnectionHandlerID, client_id, uid, nick);
    const std::string display = nick.empty() ? uid : nick;

    switch (menuItemID) {
        case kMenuClientToggle: {
            bool enabled = false;
            std::string err;
            if (g_manager->ToggleUserEnabled(uid, nick, &enabled, &err)) {
                auto cfg = g_manager->GetConfigCopy();
                auto it = cfg.users.find(uid);
                const std::string strength =
                    (it != cfg.users.end()) ? ts3denoise::StrengthLabel(it->second.atten_lim_db) : "标准(25dB)";
                PrintCurrentTab(
                    enabled ? ("[UserDenoiser] 已开启对「" + display + "」的降噪 [" + strength + "]。")
                            : ("[UserDenoiser] 已关闭对「" + display + "」的降噪。"));
            } else {
                PrintCurrentTab("[UserDenoiser] 操作失败：" + err);
            }
            break;
        }
        case kMenuClientLight:
        case kMenuClientStandard:
        case kMenuClientStrong: {
            const float db = (menuItemID == kMenuClientLight)
                                 ? 15.0f
                                 : (menuItemID == kMenuClientStandard ? 25.0f : 100.0f);
            std::string err;
            if (g_manager->SetUserAttenLim(uid, nick, db, &err)) {
                PrintCurrentTab(
                    "[UserDenoiser] 已设置「" + display + "」降噪强度：" +
                    ts3denoise::StrengthLabel(db) + "。");
            } else {
                PrintCurrentTab("[UserDenoiser] 设置强度失败：" + err);
            }
            break;
        }
        case kMenuClientToggleHighpass: {
            bool hp = true;
            std::string err;
            if (g_manager->ToggleUserHighpass(uid, nick, &hp, &err)) {
                PrintCurrentTab(
                    "[UserDenoiser] 「" + display + "」80Hz 低切滤波：" + (hp ? "已开启。" : "已关闭。"));
            } else {
                PrintCurrentTab("[UserDenoiser] 切换低切失败：" + err);
            }
            break;
        }
        case kMenuClientRemove: {
            bool existed = false;
            g_manager->RemoveUserRule(uid, &existed);
            PrintCurrentTab(
                existed ? ("[UserDenoiser] 已移除「" + display + "」的降噪规则。")
                        : ("[UserDenoiser] 「" + display + "」当前没有已保存的降噪规则。"));
            break;
        }
        default:
            break;
    }

    g_manager->EnsureStereoEnginesIfNeeded();
    RefreshClientInfoPanel(serverConnectionHandlerID, client_id);
}

void ts3plugin_onConnectStatusChangeEvent(
    uint64 serverConnectionHandlerID,
    int newStatus,
    unsigned int errorNumber) {
    (void)errorNumber;
    if (!g_manager) {
        return;
    }
    if (newStatus == STATUS_CONNECTION_ESTABLISHED) {
        SyncServerClients(serverConnectionHandlerID);
        WarnIfNativeDenoiseEnabled(serverConnectionHandlerID);
    } else if (newStatus == STATUS_DISCONNECTED) {
        g_manager->ClearServer(serverConnectionHandlerID);
    }
}

void ts3plugin_onClientMoveEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    uint64 oldChannelID,
    uint64 newChannelID,
    int visibility,
    const char* moveMessage) {
    (void)oldChannelID;
    (void)visibility;
    (void)moveMessage;
    if (!g_manager) {
        return;
    }
    if (newChannelID == 0) {
        g_manager->RemoveClient(serverConnectionHandlerID, clientID);
        return;
    }
    std::string uid;
    std::string nick;
    bool is_self = false;
    if (QueryClientMeta(serverConnectionHandlerID, clientID, uid, nick, is_self) && !is_self) {
        g_manager->RegisterOrUpdateClient(serverConnectionHandlerID, clientID, uid, nick);
    }
}

void ts3plugin_onClientMoveSubscriptionEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    uint64 oldChannelID,
    uint64 newChannelID,
    int visibility) {
    ts3plugin_onClientMoveEvent(
        serverConnectionHandlerID, clientID, oldChannelID, newChannelID, visibility, nullptr);
}

void ts3plugin_onClientMoveTimeoutEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    uint64 oldChannelID,
    uint64 newChannelID,
    int visibility,
    const char* timeoutMessage) {
    (void)oldChannelID;
    (void)newChannelID;
    (void)visibility;
    (void)timeoutMessage;
    if (g_manager) {
        g_manager->RemoveClient(serverConnectionHandlerID, clientID);
    }
}

void ts3plugin_onClientMoveMovedEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    uint64 oldChannelID,
    uint64 newChannelID,
    int visibility,
    anyID moverID,
    const char* moverName,
    const char* moverUniqueIdentifier,
    const char* moveMessage) {
    (void)moverID;
    (void)moverName;
    (void)moverUniqueIdentifier;
    ts3plugin_onClientMoveEvent(
        serverConnectionHandlerID, clientID, oldChannelID, newChannelID, visibility, moveMessage);
}

void ts3plugin_onClientKickFromServerEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    uint64 oldChannelID,
    uint64 newChannelID,
    int visibility,
    anyID kickerID,
    const char* kickerName,
    const char* kickerUniqueIdentifier,
    const char* kickMessage) {
    (void)oldChannelID;
    (void)newChannelID;
    (void)visibility;
    (void)kickerID;
    (void)kickerName;
    (void)kickerUniqueIdentifier;
    (void)kickMessage;
    if (g_manager) {
        g_manager->RemoveClient(serverConnectionHandlerID, clientID);
    }
}

void ts3plugin_onClientBanFromServerEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    uint64 oldChannelID,
    uint64 newChannelID,
    int visibility,
    anyID kickerID,
    const char* kickerName,
    const char* kickerUniqueIdentifier,
    uint64 time,
    const char* kickMessage) {
    (void)oldChannelID;
    (void)newChannelID;
    (void)visibility;
    (void)kickerID;
    (void)kickerName;
    (void)kickerUniqueIdentifier;
    (void)time;
    (void)kickMessage;
    if (g_manager) {
        g_manager->RemoveClient(serverConnectionHandlerID, clientID);
    }
}

void ts3plugin_onTalkStatusChangeEvent(
    uint64 serverConnectionHandlerID,
    int status,
    int isReceivedWhisper,
    anyID clientID) {
    (void)isReceivedWhisper;
    if (!g_manager || serverConnectionHandlerID == 0 || clientID == 0) {
        return;
    }
    const bool talking = (status == STATUS_TALKING);
    const uint64_t now_ms = NowSteadyMs();

    if (g_ts3_functions.getClientID) {
        anyID my_id = 0;
        if (g_ts3_functions.getClientID(serverConnectionHandlerID, &my_id) == ERROR_ok &&
            my_id == clientID) {
            g_manager->OnSelfTalkStatusChanged(talking, now_ms);
            if (talking) {
                g_manager->EnsureStereoEnginesIfNeeded();
            }
            return;
        }
    }

    if (!g_manager->GetClientUid(serverConnectionHandlerID, clientID).has_value()) {
        std::string uid;
        std::string nick;
        bool is_self = false;
        if (QueryClientMeta(serverConnectionHandlerID, clientID, uid, nick, is_self) && !is_self) {
            g_manager->RegisterOrUpdateClient(serverConnectionHandlerID, clientID, uid, nick);
        }
    }
    g_manager->OnClientTalkStatusChanged(serverConnectionHandlerID, clientID, talking, now_ms);
    if (talking) {
        g_manager->EnsureStereoEnginesIfNeeded();
    }
}

void ts3plugin_onEditPlaybackVoiceDataEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    short* samples,
    int sampleCount,
    int channels) {
    if (!g_manager) {
        return;
    }
    g_manager->ProcessPlaybackAudio(
        serverConnectionHandlerID, clientID, samples, sampleCount, channels);
}

void ts3plugin_onEditCapturedVoiceDataEvent(
    uint64 serverConnectionHandlerID,
    short* samples,
    int sampleCount,
    int channels,
    int* edited) {
    (void)serverConnectionHandlerID;
    if (!g_manager) {
        return;
    }
    if (g_manager->ProcessCaptureAudio(samples, sampleCount, channels) && edited) {
        *edited |= 1;
    }
}

} // extern "C"
