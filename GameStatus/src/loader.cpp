#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <filesystem>
#include <string>

#include "teamspeak/public_definitions.h"
#include "ts3_functions.h"
#include "plugin.h"

#include "ab_slot.hpp"

namespace {

constexpr int kExpectedApiVersion = 26;
constexpr const char* kFallbackName = "Steam Game Status";
constexpr const char* kFallbackVersion = "1.5.0-loader";
constexpr const char* kFallbackAuthor = "TSplugins";
constexpr const char* kFallbackDesc =
    "Steam Game Status Thin Loader (core_win64.dll missing in slot_a/slot_b).";

struct CoreExports {
    const char* (*name)() = nullptr;
    const char* (*version)() = nullptr;
    int (*apiVersion)() = nullptr;
    const char* (*author)() = nullptr;
    const char* (*description)() = nullptr;
    void (*setFunctionPointers)(const struct TS3Functions funcs) = nullptr;
    int (*init)() = nullptr;
    void (*shutdown)() = nullptr;
    int (*offersConfigure)() = nullptr;
    void (*configure)(void* handle, void* qParentWidget) = nullptr;
    void (*registerPluginID)(const char* id) = nullptr;
    void (*freeMemory)(void* data) = nullptr;
    void (*initMenus)(struct PluginMenuItem*** menuItems, char** menuIcon) = nullptr;
    void (*onMenuItemEvent)(uint64 schid, enum PluginMenuType type, int menuItemID, uint64 selectedItemID) = nullptr;
    void (*currentServerConnectionChanged)(uint64 schid) = nullptr;
    void (*onConnectStatusChangeEvent)(uint64 schid, int newStatus, unsigned int errorNumber) = nullptr;
    void (*onUpdateClientEvent)(uint64 schid, anyID clientID, anyID invokerID, const char* invokerName, const char* invokerUniqueIdentifier) = nullptr;
};

HMODULE g_loader_module = nullptr;
HMODULE g_core_module = nullptr;
CoreExports g_core{};

bool g_load_attempted = false;
bool g_tried_fallback = false;
ts3steam::SlotId g_loaded_slot = ts3steam::SlotId::A;
ts3steam::SlotState g_initial_state{};

bool g_has_cached_funcs = false;
struct TS3Functions g_cached_funcs{};
std::string g_cached_plugin_id;

std::filesystem::path GetAbRootDir() {
    wchar_t path_buf[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(
        g_loader_module, path_buf, static_cast<DWORD>(sizeof(path_buf) / sizeof(path_buf[0])));
    if (len == 0) {
        return {};
    }
    return std::filesystem::path(path_buf).parent_path() / L"steam_game_status";
}

std::filesystem::path GetStateFilePath() {
    const std::filesystem::path root = GetAbRootDir();
    if (root.empty()) {
        return {};
    }
    return root / L"active_slot.ini";
}

std::filesystem::path GetSlotDllPath(ts3steam::SlotId slot) {
    const std::filesystem::path root = GetAbRootDir();
    if (root.empty()) {
        return {};
    }
    return root / ts3steam::SlotDirName(slot) / L"core_win64.dll";
}

template <typename Fn>
bool ResolveSymbol(HMODULE mod, const char* symbol, Fn& out_fn) {
    out_fn = reinterpret_cast<Fn>(GetProcAddress(mod, symbol));
    return out_fn != nullptr;
}

void UnloadCoreModule() {
    if (g_core_module) {
        FreeLibrary(g_core_module);
        g_core_module = nullptr;
    }
    g_core = CoreExports{};
}

bool LoadSlot(ts3steam::SlotId slot) {
    const std::filesystem::path dll_path = GetSlotDllPath(slot);
    if (dll_path.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(dll_path, ec)) {
        return false;
    }

    HMODULE mod = LoadLibraryW(dll_path.c_str());
    if (!mod) {
        return false;
    }

    CoreExports exp{};
    const bool ok =
        ResolveSymbol(mod, "ts3plugin_name", exp.name) &&
        ResolveSymbol(mod, "ts3plugin_version", exp.version) &&
        ResolveSymbol(mod, "ts3plugin_apiVersion", exp.apiVersion) &&
        ResolveSymbol(mod, "ts3plugin_author", exp.author) &&
        ResolveSymbol(mod, "ts3plugin_description", exp.description) &&
        ResolveSymbol(mod, "ts3plugin_setFunctionPointers", exp.setFunctionPointers) &&
        ResolveSymbol(mod, "ts3plugin_init", exp.init) &&
        ResolveSymbol(mod, "ts3plugin_shutdown", exp.shutdown) &&
        ResolveSymbol(mod, "ts3plugin_offersConfigure", exp.offersConfigure) &&
        ResolveSymbol(mod, "ts3plugin_configure", exp.configure) &&
        ResolveSymbol(mod, "ts3plugin_registerPluginID", exp.registerPluginID) &&
        ResolveSymbol(mod, "ts3plugin_freeMemory", exp.freeMemory) &&
        ResolveSymbol(mod, "ts3plugin_initMenus", exp.initMenus) &&
        ResolveSymbol(mod, "ts3plugin_onMenuItemEvent", exp.onMenuItemEvent) &&
        ResolveSymbol(mod, "ts3plugin_currentServerConnectionChanged", exp.currentServerConnectionChanged) &&
        ResolveSymbol(mod, "ts3plugin_onConnectStatusChangeEvent", exp.onConnectStatusChangeEvent) &&
        ResolveSymbol(mod, "ts3plugin_onUpdateClientEvent", exp.onUpdateClientEvent);

    if (!ok || exp.apiVersion() != kExpectedApiVersion) {
        FreeLibrary(mod);
        return false;
    }

    g_core_module = mod;
    g_core = exp;
    g_loaded_slot = slot;
    return true;
}

void PersistSlotConfirmed(ts3steam::SlotId slot) {
    const std::filesystem::path state_path = GetStateFilePath();
    if (state_path.empty()) {
        return;
    }
    ts3steam::SlotState confirmed;
    confirmed.active = slot;
    confirmed.pending = false;
    if (g_core.version) {
        const char* ver = g_core.version();
        if (ver) {
            confirmed.version = ver;
        }
    }
    ts3steam::SaveSlotStateFileAtomic(state_path, confirmed);
}

bool EnsureCoreLoaded() {
    if (g_core_module) {
        return true;
    }
    if (g_load_attempted) {
        return false;
    }
    g_load_attempted = true;

    const std::filesystem::path state_path = GetStateFilePath();
    g_initial_state = ts3steam::LoadSlotStateFile(state_path);

    if (LoadSlot(g_initial_state.active)) {
        return true;
    }

    g_tried_fallback = true;
    const ts3steam::SlotId fallback = ts3steam::OtherSlot(g_initial_state.active);
    if (LoadSlot(fallback)) {
        PersistSlotConfirmed(fallback);
        return true;
    }
    return false;
}

void ReplayCachedRegistrations() {
    if (g_has_cached_funcs && g_core.setFunctionPointers) {
        g_core.setFunctionPointers(g_cached_funcs);
    }
    if (!g_cached_plugin_id.empty() && g_core.registerPluginID) {
        g_core.registerPluginID(g_cached_plugin_id.c_str());
    }
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    (void)lpReserved;
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_loader_module = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

extern "C" {

const char* ts3plugin_name() {
    if (EnsureCoreLoaded() && g_core.name) {
        return g_core.name();
    }
    return kFallbackName;
}

const char* ts3plugin_version() {
    if (EnsureCoreLoaded() && g_core.version) {
        return g_core.version();
    }
    return kFallbackVersion;
}

int ts3plugin_apiVersion() {
    if (EnsureCoreLoaded() && g_core.apiVersion) {
        return g_core.apiVersion();
    }
    return kExpectedApiVersion;
}

const char* ts3plugin_author() {
    if (EnsureCoreLoaded() && g_core.author) {
        return g_core.author();
    }
    return kFallbackAuthor;
}

const char* ts3plugin_description() {
    if (EnsureCoreLoaded() && g_core.description) {
        return g_core.description();
    }
    return kFallbackDesc;
}

void ts3plugin_setFunctionPointers(const struct TS3Functions funcs) {
    g_cached_funcs = funcs;
    g_has_cached_funcs = true;
    if (EnsureCoreLoaded() && g_core.setFunctionPointers) {
        g_core.setFunctionPointers(funcs);
    }
}

int ts3plugin_init() {
    if (!EnsureCoreLoaded() || !g_core.init) {
        return 1;
    }

    int rc = g_core.init();
    if (rc == 0) {
        if (g_initial_state.pending) {
            PersistSlotConfirmed(g_loaded_slot);
            g_initial_state.pending = false;
        }
        return 0;
    }

    if (!g_tried_fallback) {
        const ts3steam::SlotId failed_slot = g_loaded_slot;
        UnloadCoreModule();
        g_tried_fallback = true;

        const ts3steam::SlotId fallback = ts3steam::OtherSlot(failed_slot);
        if (LoadSlot(fallback)) {
            ReplayCachedRegistrations();
            rc = g_core.init();
            if (rc == 0) {
                PersistSlotConfirmed(fallback);
                g_initial_state.active = fallback;
                g_initial_state.pending = false;
                return 0;
            }
        }
        UnloadCoreModule();
    }

    return rc;
}

void ts3plugin_shutdown() {
    if (g_core_module && g_core.shutdown) {
        g_core.shutdown();
    }
    UnloadCoreModule();
    g_load_attempted = false;
    g_tried_fallback = false;
}

int ts3plugin_offersConfigure() {
    if (EnsureCoreLoaded() && g_core.offersConfigure) {
        return g_core.offersConfigure();
    }
    return PLUGIN_OFFERS_NO_CONFIGURE;
}

void ts3plugin_configure(void* handle, void* qParentWidget) {
    if (EnsureCoreLoaded() && g_core.configure) {
        g_core.configure(handle, qParentWidget);
    }
}

void ts3plugin_registerPluginID(const char* id) {
    if (id) {
        g_cached_plugin_id = id;
    } else {
        g_cached_plugin_id.clear();
    }
    if (EnsureCoreLoaded() && g_core.registerPluginID) {
        g_core.registerPluginID(id);
    }
}

void ts3plugin_freeMemory(void* data) {
    // 核心 DLL 使用独立 /MT 堆，必须转发回核心 DLL 自身释放
    if (g_core_module && g_core.freeMemory) {
        g_core.freeMemory(data);
    }
}

void ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon) {
    if (EnsureCoreLoaded() && g_core.initMenus) {
        g_core.initMenus(menuItems, menuIcon);
        return;
    }
    if (menuItems) {
        *menuItems = nullptr;
    }
    if (menuIcon) {
        *menuIcon = nullptr;
    }
}

void ts3plugin_onMenuItemEvent(
    uint64 serverConnectionHandlerID,
    enum PluginMenuType type,
    int menuItemID,
    uint64 selectedItemID) {
    if (g_core_module && g_core.onMenuItemEvent) {
        g_core.onMenuItemEvent(serverConnectionHandlerID, type, menuItemID, selectedItemID);
    }
}

void ts3plugin_currentServerConnectionChanged(uint64 serverConnectionHandlerID) {
    if (g_core_module && g_core.currentServerConnectionChanged) {
        g_core.currentServerConnectionChanged(serverConnectionHandlerID);
    }
}

void ts3plugin_onConnectStatusChangeEvent(
    uint64 serverConnectionHandlerID,
    int newStatus,
    unsigned int errorNumber) {
    if (g_core_module && g_core.onConnectStatusChangeEvent) {
        g_core.onConnectStatusChangeEvent(serverConnectionHandlerID, newStatus, errorNumber);
    }
}

void ts3plugin_onUpdateClientEvent(
    uint64 serverConnectionHandlerID,
    anyID clientID,
    anyID invokerID,
    const char* invokerName,
    const char* invokerUniqueIdentifier) {
    if (g_core_module && g_core.onUpdateClientEvent) {
        g_core.onUpdateClientEvent(
            serverConnectionHandlerID, clientID, invokerID, invokerName, invokerUniqueIdentifier);
    }
}

} // extern "C"
