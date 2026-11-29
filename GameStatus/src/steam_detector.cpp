#include "steam_detector.hpp"

#include "steam_appinfo.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace ts3steam {

namespace {

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

struct VdfToken {
    enum class Kind { String, OpenBrace, CloseBrace };
    Kind kind;
    std::string value;
};

std::vector<VdfToken> TokenizeVdf(std::string_view content) {
    std::vector<VdfToken> tokens;
    size_t i = 0;
    const size_t n = content.size();

    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(content[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        // 跳过 // 注释
        if (c == '/' && i + 1 < n && content[i + 1] == '/') {
            i += 2;
            while (i < n && content[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '{') {
            tokens.push_back({VdfToken::Kind::OpenBrace, {}});
            ++i;
            continue;
        }
        if (c == '}') {
            tokens.push_back({VdfToken::Kind::CloseBrace, {}});
            ++i;
            continue;
        }
        if (c == '"') {
            ++i;
            std::string val;
            while (i < n && content[i] != '"') {
                if (content[i] == '\\' && i + 1 < n) {
                    const char next = content[i + 1];
                    if (next == '\\' || next == '"') {
                        val.push_back(next);
                        i += 2;
                        continue;
                    }
                    if (next == 'n') {
                        val.push_back('\n');
                        i += 2;
                        continue;
                    }
                    if (next == 't') {
                        val.push_back('\t');
                        i += 2;
                        continue;
                    }
                }
                val.push_back(content[i]);
                ++i;
            }
            if (i < n && content[i] == '"') {
                ++i;
            }
            tokens.push_back({VdfToken::Kind::String, std::move(val)});
            continue;
        }

        // 未加引号的裸 token
        std::string val;
        while (i < n) {
            const unsigned char ch = static_cast<unsigned char>(content[i]);
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' ||
                ch == '{' || ch == '}' || ch == '"') {
                break;
            }
            val.push_back(content[i]);
            ++i;
        }
        if (!val.empty()) {
            tokens.push_back({VdfToken::Kind::String, std::move(val)});
        }
    }

    return tokens;
}

std::optional<std::string> ReadFileUtf8(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return std::nullopt;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

#ifdef _WIN32
std::string WideToUtf8(const std::wstring& wstr) {
    if (wstr.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

bool ParseStrictUint32Wide(const wchar_t* str, uint32_t& out) {
    if (!str || *str == L'\0') {
        return false;
    }
    uint64_t acc = 0;
    for (const wchar_t* p = str; *p != L'\0'; ++p) {
        if (*p < L'0' || *p > L'9') {
            return false;
        }
        acc = acc * 10 + static_cast<uint64_t>(*p - L'0');
        if (acc > 0xFFFFFFFFull) {
            return false;
        }
    }
    out = static_cast<uint32_t>(acc);
    return true;
}
#endif

} // namespace

std::filesystem::path Utf8ToPath(std::string_view utf8) {
#ifdef _WIN32
    return std::filesystem::path(Utf8ToWide(utf8));
#else
    return std::filesystem::path(std::string(utf8));
#endif
}

std::vector<std::string> ParseLibraryFoldersVdf(std::string_view vdf_content) {
    std::vector<std::string> paths;
    const std::vector<VdfToken> tokens = TokenizeVdf(vdf_content);

    int depth = 0;
    std::optional<std::string> pending_key;

    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto& tok = tokens[i];
        if (tok.kind == VdfToken::Kind::OpenBrace) {
            ++depth;
            pending_key.reset();
        } else if (tok.kind == VdfToken::Kind::CloseBrace) {
            if (depth > 0) {
                --depth;
            }
            pending_key.reset();
        } else {
            // 如果下一个 token 是 '{'，则当前字符串是节名，而不是键值对
            if (i + 1 < tokens.size() && tokens[i + 1].kind == VdfToken::Kind::OpenBrace) {
                pending_key.reset();
                continue;
            }
            if (!pending_key.has_value()) {
                pending_key = tok.value;
            } else {
                if (depth >= 2 && EqualsIgnoreCaseAscii(*pending_key, "path") && !tok.value.empty()) {
                    if (std::find(paths.begin(), paths.end(), tok.value) == paths.end()) {
                        paths.push_back(tok.value);
                    }
                }
                pending_key.reset();
            }
        }
    }

    return paths;
}

std::optional<std::string> ParseAppManifestName(std::string_view acf_content) {
    const std::vector<VdfToken> tokens = TokenizeVdf(acf_content);

    int depth = 0;
    bool in_app_state = false;
    int app_state_depth = 0;
    std::optional<std::string> pending_key;
    std::optional<std::string> last_section;

    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto& tok = tokens[i];
        if (tok.kind == VdfToken::Kind::OpenBrace) {
            ++depth;
            if (!in_app_state && last_section.has_value() &&
                EqualsIgnoreCaseAscii(*last_section, "AppState")) {
                in_app_state = true;
                app_state_depth = depth;
            }
            pending_key.reset();
            last_section.reset();
        } else if (tok.kind == VdfToken::Kind::CloseBrace) {
            if (in_app_state && depth == app_state_depth) {
                in_app_state = false;
            }
            if (depth > 0) {
                --depth;
            }
            pending_key.reset();
            last_section.reset();
        } else {
            if (i + 1 < tokens.size() && tokens[i + 1].kind == VdfToken::Kind::OpenBrace) {
                last_section = tok.value;
                pending_key.reset();
                continue;
            }
            if (!pending_key.has_value()) {
                pending_key = tok.value;
            } else {
                if (in_app_state && depth == app_state_depth &&
                    EqualsIgnoreCaseAscii(*pending_key, "name") && !tok.value.empty()) {
                    return tok.value;
                }
                pending_key.reset();
            }
        }
    }

    return std::nullopt;
}

std::optional<std::string> ResolveSteamGameNameFromDisk(
    uint32_t app_id,
    const std::filesystem::path& steam_root) {
    if (app_id == 0 || steam_root.empty()) {
        return std::nullopt;
    }

    const std::string manifest_filename = "appmanifest_" + std::to_string(app_id) + ".acf";
    std::vector<std::filesystem::path> library_roots;
    library_roots.push_back(steam_root);

    const std::filesystem::path vdf_path = steam_root / "steamapps" / "libraryfolders.vdf";
    if (auto vdf_content = ReadFileUtf8(vdf_path)) {
        const auto extra_libs = ParseLibraryFoldersVdf(*vdf_content);
        for (const auto& lib_utf8 : extra_libs) {
            std::filesystem::path lib_path = Utf8ToPath(lib_utf8);
            if (!lib_path.empty()) {
                library_roots.push_back(std::move(lib_path));
            }
        }
    }

    for (const auto& lib : library_roots) {
        std::error_code ec;
        const std::filesystem::path acf_path = lib / "steamapps" / manifest_filename;
        if (!std::filesystem::exists(acf_path, ec)) {
            continue;
        }
        if (auto acf_content = ReadFileUtf8(acf_path)) {
            if (auto name = ParseAppManifestName(*acf_content)) {
                return name;
            }
        }
    }

    return std::nullopt;
}

SteamDetector::~SteamDetector() {
    Stop();
}

std::optional<std::filesystem::path> SteamDetector::ReadSteamPathFromRegistry() {
#ifdef _WIN32
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return std::nullopt;
    }

    wchar_t buf[1024]{};
    DWORD buf_bytes = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(
        hKey, L"SteamPath", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &buf_bytes);
    RegCloseKey(hKey);

    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return std::nullopt;
    }

    std::wstring path_w(buf);
    if (path_w.empty()) {
        return std::nullopt;
    }
    return std::filesystem::path(path_w);
#else
    return std::nullopt;
#endif
}

uint32_t SteamDetector::QueryRunningAppIdFromRegistry(const std::unordered_set<uint32_t>& ignore_ids) {
#ifdef _WIN32
    HKEY steam_key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &steam_key) != ERROR_SUCCESS) {
        return 0;
    }

    DWORD running_app_id = 0;
    DWORD data_size = sizeof(running_app_id);
    DWORD type = 0;
    if (RegQueryValueExW(
            steam_key, L"RunningAppID", nullptr, &type,
            reinterpret_cast<LPBYTE>(&running_app_id), &data_size) == ERROR_SUCCESS &&
        type == REG_DWORD && running_app_id != 0) {
        if (ignore_ids.find(running_app_id) == ignore_ids.end()) {
            RegCloseKey(steam_key);
            return running_app_id;
        }
    }

    // 回退扫描 HKCU\Software\Valve\Steam\Apps\<AppID>\Running == 1
    HKEY apps_key = nullptr;
    std::vector<uint32_t> running_candidates;
    if (RegOpenKeyExW(steam_key, L"Apps", 0, KEY_READ, &apps_key) == ERROR_SUCCESS) {
        wchar_t subkey_name[128]{};
        for (DWORD idx = 0;; ++idx) {
            DWORD name_len = static_cast<DWORD>(std::size(subkey_name));
            const LONG enum_rc = RegEnumKeyExW(
                apps_key, idx, subkey_name, &name_len, nullptr, nullptr, nullptr, nullptr);
            if (enum_rc == ERROR_NO_MORE_ITEMS) {
                break;
            }
            if (enum_rc != ERROR_SUCCESS) {
                continue;
            }

            uint32_t app_id = 0;
            if (!ParseStrictUint32Wide(subkey_name, app_id) || app_id == 0) {
                continue;
            }
            if (ignore_ids.find(app_id) != ignore_ids.end()) {
                continue;
            }

            HKEY app_key = nullptr;
            if (RegOpenKeyExW(apps_key, subkey_name, 0, KEY_READ, &app_key) == ERROR_SUCCESS) {
                DWORD is_running = 0;
                DWORD run_size = sizeof(is_running);
                DWORD run_type = 0;
                if (RegQueryValueExW(
                        app_key, L"Running", nullptr, &run_type,
                        reinterpret_cast<LPBYTE>(&is_running), &run_size) == ERROR_SUCCESS &&
                    run_type == REG_DWORD && is_running == 1) {
                    running_candidates.push_back(app_id);
                }
                RegCloseKey(app_key);
            }
        }
        RegCloseKey(apps_key);
    }

    RegCloseKey(steam_key);

    if (running_candidates.empty()) {
        return 0;
    }
    std::sort(running_candidates.begin(), running_candidates.end());
    return running_candidates.front();
#else
    (void)ignore_ids;
    return 0;
#endif
}

void SteamDetector::Start(std::function<void()> on_change_notify, uint32_t poll_interval_ms) {
    if (running_.load()) {
        return;
    }
    on_change_notify_ = std::move(on_change_notify);
    poll_interval_ms_.store(poll_interval_ms);

#ifdef _WIN32
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    reg_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    running_.store(true);
    worker_ = std::thread(&SteamDetector::ThreadLoop, this);
#endif
}

void SteamDetector::SetPollIntervalMs(uint32_t ms) {
    poll_interval_ms_.store(ms);
}

void SteamDetector::Stop() {
    if (!running_.exchange(false)) {
        return;
    }

#ifdef _WIN32
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
    if (reg_event_) {
        CloseHandle(static_cast<HANDLE>(reg_event_));
        reg_event_ = nullptr;
    }
#endif
}

void SteamDetector::ThreadLoop() {
#ifdef _WIN32
    const HANDLE stop_h = static_cast<HANDLE>(stop_event_);
    const HANDLE reg_h = static_cast<HANDLE>(reg_event_);

    while (running_.load()) {
        HKEY hKey = nullptr;
        const LONG open_rc = RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Valve\\Steam",
            0,
            KEY_NOTIFY | KEY_READ,
            &hKey);

        if (open_rc != ERROR_SUCCESS) {
            // Steam 注册表键不存在时按 poll_interval_ms（或 5 秒）等待，确保非 Steam 进程检测依然工作
            const uint32_t poll_ms = poll_interval_ms_.load();
            const DWORD wait_ms = poll_ms > 0 ? poll_ms : 5000u;
            const DWORD wait_rc = WaitForSingleObject(stop_h, wait_ms);
            if (wait_rc == WAIT_OBJECT_0) {
                break;
            }
            if (wait_rc == WAIT_TIMEOUT && poll_ms > 0 && on_change_notify_) {
                on_change_notify_();
            }
            continue;
        }

        while (running_.load()) {
            const LONG notify_rc = RegNotifyChangeKeyValue(
                hKey,
                TRUE,
                REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME,
                reg_h,
                TRUE);

            if (notify_rc != ERROR_SUCCESS) {
                break;
            }

            HANDLE handles[2] = {stop_h, reg_h};
            const uint32_t poll_ms = poll_interval_ms_.load();
            const DWORD timeout = poll_ms > 0 ? poll_ms : INFINITE;
            const DWORD wait_rc = WaitForMultipleObjects(2, handles, FALSE, timeout);
            if (wait_rc == WAIT_OBJECT_0) {
                // 收到停止信号
                RegCloseKey(hKey);
                return;
            }
            if (wait_rc == WAIT_OBJECT_0 + 1) {
                if (on_change_notify_) {
                    on_change_notify_();
                }
            } else if (wait_rc == WAIT_TIMEOUT) {
                if (on_change_notify_) {
                    on_change_notify_();
                }
            } else {
                break;
            }
        }

        RegCloseKey(hKey);
        if (WaitForSingleObject(stop_h, 1000) == WAIT_OBJECT_0) {
            break;
        }
    }
#endif
}

std::optional<std::string> SteamDetector::ResolveGameName(uint32_t app_id, bool prefer_chinese_name) {
    if (app_id == 0) {
        return std::nullopt;
    }
    const uint64_t cache_key =
        (static_cast<uint64_t>(app_id) << 1) | (prefer_chinese_name ? 1ull : 0ull);
    auto it = name_cache_.find(cache_key);
    if (it != name_cache_.end()) {
        return it->second;
    }

    if (!cached_steam_root_.has_value()) {
        cached_steam_root_ = ReadSteamPathFromRegistry();
    }
    if (!cached_steam_root_.has_value()) {
        return std::nullopt;
    }

    if (prefer_chinese_name) {
        if (auto localized = ResolveLocalizedNameFromAppInfoFile(app_id, *cached_steam_root_)) {
            name_cache_.emplace(cache_key, *localized);
            return localized;
        }
    }

    if (auto name = ResolveSteamGameNameFromDisk(app_id, *cached_steam_root_)) {
        name_cache_.emplace(cache_key, *name);
        return name;
    }
    return std::nullopt;
}

void SteamDetector::ClearCache() {
    name_cache_.clear();
    cached_steam_root_.reset();
}

} // namespace ts3steam
