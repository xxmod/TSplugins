#include "process_detector.hpp"

#include <cctype>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <TlHelp32.h>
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

#ifdef _WIN32
std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || *wstr == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}
#endif

} // namespace

std::optional<std::string> MatchRunningProcessAlias(
    const std::vector<std::string>& running_exes,
    const std::vector<ProcessAlias>& aliases) {
    for (const auto& alias : aliases) {
        if (alias.exe_name.empty() || alias.display_name.empty()) {
            continue;
        }
        for (const auto& exe : running_exes) {
            if (EqualsIgnoreCaseAscii(exe, alias.exe_name)) {
                return alias.display_name;
            }
        }
    }
    return std::nullopt;
}

std::vector<std::string> EnumerateRunningProcessNames() {
    std::vector<std::string> names;
#ifdef _WIN32
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return names;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            std::string utf8 = WideToUtf8(entry.szExeFile);
            if (!utf8.empty()) {
                names.push_back(std::move(utf8));
            }
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
#endif
    return names;
}

std::optional<std::string> QueryRunningProcessDisplayName(
    const std::vector<ProcessAlias>& aliases) {
    if (aliases.empty()) {
        return std::nullopt;
    }
    const std::vector<std::string> running = EnumerateRunningProcessNames();
    return MatchRunningProcessAlias(running, aliases);
}

} // namespace ts3steam
