#include "rules_updater.hpp"

#include "config.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <winhttp.h>

#include <fstream>
#include <vector>

namespace ts3steam {

namespace {

constexpr size_t kMaxRulesBytes = 1024u * 1024u; // 1 MB 上限保护
constexpr DWORD kTimeoutMs = 5000;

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

bool AtomicWriteFile(const std::filesystem::path& target, const std::string& data) {
    std::error_code ec;
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }

    std::filesystem::path tmp = target;
    tmp += L".tmp";

    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
        ofs.close();
    }

    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(target, ec);
        ec.clear();
        std::filesystem::rename(tmp, target, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    return true;
}

} // namespace

RulesUpdater::~RulesUpdater() {
    Stop();
}

void RulesUpdater::CloseActiveHandles() {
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

void RulesUpdater::Stop() {
    cancelled_.store(true);
    CloseActiveHandles();
    if (worker_.joinable()) {
        worker_.join();
    }
    busy_.store(false);
}

void RulesUpdater::TriggerUpdateAsync(
    std::string url,
    std::filesystem::path cache_path,
    std::function<void(bool ok, std::string message)> on_done) {
    if (url.empty()) {
        if (on_done) {
            on_done(false, "云端规则库地址为空。");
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
        [this, url = std::move(url), cache_path = std::move(cache_path), on_done = std::move(on_done)]() mutable {
            std::string msg;
            const bool ok = DownloadAndSave(url, cache_path, msg);
            busy_.store(false);
            if (!cancelled_.load() && on_done) {
                on_done(ok, std::move(msg));
            }
        });
}

bool RulesUpdater::DownloadAndSave(
    const std::string& url,
    const std::filesystem::path& cache_path,
    std::string& out_msg) {
    const std::wstring url_w = Utf8ToWide(url);
    if (url_w.empty()) {
        out_msg = "规则 URL 编码无效。";
        return false;
    }

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url_w.c_str(), static_cast<DWORD>(url_w.size()), 0, &uc)) {
        out_msg = "无法解析规则 URL。";
        return false;
    }

    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        out_msg = "仅支持 HTTP/HTTPS 规则地址。";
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
        L"TS3-SteamGameStatus/1.3",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!session) {
        session = WinHttpOpen(
            L"TS3-SteamGameStatus/1.3",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (!session) {
        out_msg = "初始化 WinHTTP 失败。";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (cancelled_.load()) {
            WinHttpCloseHandle(session);
            out_msg = "已取消。";
            return false;
        }
        h_session_ = session;
    }

    WinHttpSetTimeouts(session, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    if (!connect) {
        CloseActiveHandles();
        out_msg = "连接规则服务器失败。";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (cancelled_.load()) {
            WinHttpCloseHandle(connect);
            CloseActiveHandles();
            out_msg = "已取消。";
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
        out_msg = "创建 HTTP 请求失败。";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (cancelled_.load()) {
            WinHttpCloseHandle(request);
            CloseActiveHandles();
            out_msg = "已取消。";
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
        out_msg = "拉取云端规则超时或网络不可达。";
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
        out_msg = "云端规则返回异常状态码: " + std::to_string(status_code);
        return false;
    }

    std::string body;
    while (!cancelled_.load()) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) {
            CloseActiveHandles();
            out_msg = "读取云端规则数据失败。";
            return false;
        }
        if (avail == 0) {
            break;
        }
        if (body.size() + avail > kMaxRulesBytes) {
            CloseActiveHandles();
            out_msg = "云端规则文件过大（超过 1 MB）。";
            return false;
        }
        const size_t old_size = body.size();
        body.resize(old_size + avail);
        DWORD read_bytes = 0;
        if (!WinHttpReadData(request, body.data() + old_size, avail, &read_bytes)) {
            CloseActiveHandles();
            out_msg = "接收云端规则内容中断。";
            return false;
        }
        body.resize(old_size + read_bytes);
    }

    CloseActiveHandles();

    if (cancelled_.load()) {
        out_msg = "已取消。";
        return false;
    }

    const RemoteRules parsed = ParseRemoteRulesString(body);
    if (parsed.IsEmpty()) {
        out_msg = "云端返回内容未包含有效规则，已忽略覆盖。";
        return false;
    }

    if (!AtomicWriteFile(cache_path, body)) {
        out_msg = "写入本地云端规则缓存失败。";
        return false;
    }

    const size_t total_rules =
        parsed.ignore_app_ids.size() + parsed.aliases.size() + parsed.process_aliases.size();
    out_msg = "已更新云端规则库（共 " + std::to_string(total_rules) + " 条规则）。";
    return true;
}

} // namespace ts3steam
