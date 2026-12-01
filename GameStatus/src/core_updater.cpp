#include "core_updater.hpp"

#include "ab_slot.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <winhttp.h>

namespace ts3steam {

namespace {

constexpr int kSupportedApiVersion = 26;
constexpr size_t kMaxManifestBytes = 64u * 1024u;
constexpr size_t kMaxCoreDllBytes = 16u * 1024u * 1024u;
constexpr DWORD kManifestTimeoutMs = 10000;
constexpr DWORD kDllTimeoutMs = 30000;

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

} // namespace

CoreUpdater::~CoreUpdater() {
    Stop();
}

void CoreUpdater::CloseActiveHandles() {
    std::lock_guard<std::mutex> lock(handle_mutex_);
    if (h_request_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(h_request_));
        h_request_ = nullptr;
    }
    if (h_connect_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(h_connect_));
        h_connect_ = nullptr;
    }
    if (h_session_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(h_session_));
        h_session_ = nullptr;
    }
}

void CoreUpdater::Stop() {
    cancelled_.store(true);
    CloseActiveHandles();
    if (worker_.joinable()) {
        worker_.join();
    }
    busy_.store(false);
}

void CoreUpdater::TriggerCheckAndStageAsync(
    std::string manifest_url,
    std::string current_version,
    std::filesystem::path current_module_path,
    std::function<void(bool ok, bool staged, std::string message)> on_done) {
    if (manifest_url.empty()) {
        if (on_done) {
            on_done(false, false, "未配置插件本体更新清单地址 (core_manifest_url)。");
        }
        return;
    }

    if (busy_.exchange(true)) {
        return;
    }

    if (worker_.joinable()) {
        worker_.join();
    }
    cancelled_.store(false);

    worker_ = std::thread(
        [this,
         manifest_url = std::move(manifest_url),
         current_version = std::move(current_version),
         current_module_path = std::move(current_module_path),
         on_done = std::move(on_done)]() mutable {
            bool staged = false;
            std::string msg;
            const bool ok = CheckAndStage(
                manifest_url, current_version, current_module_path, staged, msg);
            busy_.store(false);
            if (!cancelled_.load() && on_done) {
                on_done(ok, staged, std::move(msg));
            }
        });
}

bool CoreUpdater::DownloadBytes(
    const std::string& url,
    size_t max_bytes,
    unsigned long timeout_ms,
    std::string& out_bytes,
    std::string& out_err) {
    out_bytes.clear();
    const std::wstring url_w = Utf8ToWide(url);
    if (url_w.empty()) {
        out_err = "更新 URL 编码无效。";
        return false;
    }

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url_w.c_str(), static_cast<DWORD>(url_w.size()), 0, &uc)) {
        out_err = "无法解析更新 URL。";
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        out_err = "仅支持 HTTP/HTTPS 更新地址。";
        return false;
    }

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path = uc.dwUrlPathLength > 0
        ? std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength)
        : std::wstring(L"/");
    if (uc.dwExtraInfoLength > 0 && uc.lpszExtraInfo) {
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }

    HINTERNET session = WinHttpOpen(
        L"TS3-SteamGameStatus/1.5",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!session) {
        session = WinHttpOpen(
            L"TS3-SteamGameStatus/1.5",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (!session) {
        out_err = "初始化 WinHTTP 失败。";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (cancelled_.load()) {
            WinHttpCloseHandle(session);
            out_err = "已取消。";
            return false;
        }
        h_session_ = session;
    }

    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    if (!connect) {
        CloseActiveHandles();
        out_err = "连接更新服务器失败。";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (cancelled_.load()) {
            WinHttpCloseHandle(connect);
            CloseActiveHandles();
            out_err = "已取消。";
            return false;
        }
        h_connect_ = connect;
    }

    const DWORD req_flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(
        connect,
        L"GET",
        path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        req_flags);
    if (!request) {
        CloseActiveHandles();
        out_err = "创建 HTTP 请求失败。";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (cancelled_.load()) {
            WinHttpCloseHandle(request);
            CloseActiveHandles();
            out_err = "已取消。";
            return false;
        }
        h_request_ = request;
    }

    if (!WinHttpSendRequest(
            request,
            WINHTTP_NO_ADDITIONAL_HEADERS,
            0,
            WINHTTP_NO_REQUEST_DATA,
            0,
            0,
            0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        CloseActiveHandles();
        out_err = "请求插件更新超时或网络不可达。";
        return false;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (!WinHttpQueryHeaders(
            request,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status_code,
            &status_size,
            WINHTTP_NO_HEADER_INDEX) ||
        status_code != 200) {
        CloseActiveHandles();
        out_err = "更新服务器返回异常状态码: " + std::to_string(status_code);
        return false;
    }

    while (!cancelled_.load()) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) {
            CloseActiveHandles();
            out_err = "读取更新响应数据失败。";
            return false;
        }
        if (avail == 0) {
            break;
        }
        if (out_bytes.size() + avail > max_bytes) {
            CloseActiveHandles();
            out_err = "更新文件体积超出安全上限。";
            return false;
        }
        const size_t old_size = out_bytes.size();
        out_bytes.resize(old_size + avail);
        DWORD read_bytes = 0;
        if (!WinHttpReadData(request, out_bytes.data() + old_size, avail, &read_bytes)) {
            CloseActiveHandles();
            out_err = "接收更新数据流中断。";
            return false;
        }
        out_bytes.resize(old_size + read_bytes);
    }

    CloseActiveHandles();
    if (cancelled_.load()) {
        out_err = "已取消。";
        return false;
    }
    return true;
}

bool CoreUpdater::CheckAndStage(
    const std::string& manifest_url,
    const std::string& current_version,
    const std::filesystem::path& current_module_path,
    bool& out_staged,
    std::string& out_msg) {
    out_staged = false;

    const auto self_slot = DetectSelfSlot(current_module_path);
    if (!self_slot.has_value()) {
        out_msg = "当前未运行在 A/B 槽位模式，已跳过本体自动更新。";
        return false;
    }

    std::string manifest_body;
    std::string err;
    if (!DownloadBytes(manifest_url, kMaxManifestBytes, kManifestTimeoutMs, manifest_body, err)) {
        out_msg = err;
        return false;
    }

    const auto manifest = ParseCoreManifestJson(manifest_body);
    if (!manifest.has_value()) {
        out_msg = "云端 manifest.json 格式无效或缺少必要字段。";
        return false;
    }

    if (manifest->api_version != kSupportedApiVersion) {
        out_msg = "云端版本 API 版本 (" + std::to_string(manifest->api_version) +
                  ") 与当前加载器不兼容，已跳过。";
        return false;
    }

    if (CompareSemVer(manifest->version, current_version) <= 0) {
        out_msg = "插件本体已是最新版本 (v" + current_version + ")。";
        return true;
    }

    const SlotId target_slot = OtherSlot(self_slot->current_slot);
    const std::filesystem::path state_path = self_slot->ab_root / L"active_slot.ini";
    const std::filesystem::path target_dll_path =
        self_slot->ab_root / SlotDirName(target_slot) / L"core_win64.dll";

    const SlotState current_state = LoadSlotStateFile(state_path);
    if (current_state.active == target_slot &&
        CompareSemVer(current_state.version, manifest->version) == 0 &&
        ComputeFileSha256Hex(target_dll_path) == manifest->sha256) {
        out_staged = true;
        out_msg = "新版本 v" + manifest->version + " 已就绪（槽位 " +
                  SlotName(target_slot) + "），重启 TeamSpeak 3 即可自动切换生效。";
        return true;
    }

    std::string dll_bytes;
    if (!DownloadBytes(manifest->url, kMaxCoreDllBytes, kDllTimeoutMs, dll_bytes, err)) {
        out_msg = "下载新版本 core_win64.dll 失败: " + err;
        return false;
    }

    if (dll_bytes.size() < 64 || dll_bytes[0] != 'M' || dll_bytes[1] != 'Z') {
        out_msg = "下载的 core_win64.dll 不是有效的 Windows PE 文件，已丢弃。";
        return false;
    }

    const std::string actual_sha = ComputeSha256Hex(
        reinterpret_cast<const uint8_t*>(dll_bytes.data()), dll_bytes.size());
    if (actual_sha.empty() || actual_sha != manifest->sha256) {
        out_msg = "新版本 core_win64.dll SHA-256 校验失败，已丢弃。";
        return false;
    }

    if (!AtomicWriteBytes(
            target_dll_path,
            reinterpret_cast<const uint8_t*>(dll_bytes.data()),
            dll_bytes.size())) {
        out_msg = "写入备用槽位 core_win64.dll 失败。";
        return false;
    }

    SlotState next_state;
    next_state.active = target_slot;
    next_state.pending = true;
    next_state.version = manifest->version;
    if (!SaveSlotStateFileAtomic(state_path, next_state)) {
        out_msg = "更新 active_slot.ini 切换标记失败。";
        return false;
    }

    out_staged = true;
    out_msg = "已下载插件本体 v" + manifest->version + " 到备用槽位（SHA-256 校验通过），重启 TeamSpeak 3 即可自动生效。";
    return true;
}

} // namespace ts3steam
