#include "version_gate.h"

#include "constants.h"
#include "internal/app.h"
#include "log.h"
#include "shell_util.h"

#include <windows.h>

#include <string>
#include <vector>

#include "internal/nlohmann/json.hpp"

namespace kx {
namespace {

constexpr DWORD kFetchTimeoutMs = 20000;
constexpr DWORD kPollSliceMs = 100;
constexpr std::size_t kMaxResponseBytes = 65536;

bool fetchUrl(const std::string& url, std::string& body) {
    wchar_t tmp[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, tmp))
        return false;
    wchar_t out[MAX_PATH]{};
    if (!GetTempFileNameW(tmp, L"kx", 0, out))
        return false;

    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(sys) + L"\\curl.exe\" -sSf -m 15 -o \"" +
        std::wstring(out) + L"\" \"" + std::wstring(url.begin(), url.end()) + L"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &si, &pi)) {
        DeleteFileW(out);
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + kFetchTimeoutMs;
    bool finished = false;
    while (!App_IsStopping()) {
        const DWORD wait = WaitForSingleObject(pi.hProcess, kPollSliceMs);
        if (wait == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        if (wait != WAIT_TIMEOUT || GetTickCount64() >= deadline)
            break;
    }

    DWORD code = 1;
    if (finished) {
        GetExitCodeProcess(pi.hProcess, &code);
    } else {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (!finished || code != 0) {
        DeleteFileW(out);
        return false;
    }

    HANDLE f = CreateFileW(out, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        DeleteFileW(out);
        return false;
    }

    body.clear();
    char chunk[4096];
    DWORD n = 0;
    while (ReadFile(f, chunk, sizeof(chunk), &n, nullptr) && n > 0) {
        if (body.size() + n > kMaxResponseBytes) {
            CloseHandle(f);
            DeleteFileW(out);
            body.clear();
            return false;
        }
        body.append(chunk, n);
    }

    CloseHandle(f);
    DeleteFileW(out);
    return !body.empty();
}

} // namespace

bool VersionGate::check() {
    lastMessage_.clear();
#ifdef _DEBUG
    return true;
#endif

    std::string body;
    if (!fetchUrl(Constants::API_URL, body)) {
        lastMessage_ = "Could not reach the update server.";
        Log::add(lastMessage_);
        return false;
    }

    nlohmann::json response = nlohmann::json::parse(body, nullptr, false);
    if (response.is_discarded() || !response.is_object()) {
        lastMessage_ = "Invalid update server response.";
        Log::add(lastMessage_);
        return false;
    }

    if (!response.contains("status") || !response.contains("version") ||
        !response.contains("message") || !response.contains("download")) {
        lastMessage_ = "Invalid update server response.";
        Log::add(lastMessage_);
        return false;
    }

    const int apiStatus = response.value("status", 0);
    const int apiVersion = response.value("version", 0);
    const std::string message = response.value("message", std::string{});
    const std::string download = response.value("download", std::string{});

    if (apiStatus == 1) {
        if (apiVersion <= Constants::APP_VERSION)
            return true;
        lastMessage_ = "Update required - opening download page.";
        Log::add(lastMessage_);
        if (!download.empty())
            openUrl(download.c_str());
        return false;
    }

    lastMessage_ = message.empty() ? std::string(Constants::APP_NAME) + " is currently disabled." : message;
    Log::add(lastMessage_);
    return false;
}

} // namespace kx
