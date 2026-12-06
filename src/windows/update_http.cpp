#include "update_http.h"
#include "build_version.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <ostream>
#include <stdexcept>

namespace Update
{
    namespace
    {
        using HttpHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
        using Clock = std::chrono::steady_clock;

        void CheckWinHttp(bool success, const char* operation)
        {
            if (success) return;
            const DWORD error = GetLastError();
            const char* detail = error == ERROR_WINHTTP_SECURE_FAILURE ? "，TLS 证书校验失败" : "";
            throw std::runtime_error(std::string("GitHub ") + operation +
                "失败（WinHTTP " + std::to_string(error) + detail + "）");
        }

        void SetOption(HINTERNET handle, DWORD option, DWORD value)
        {
            CheckWinHttp(WinHttpSetOption(handle, option, &value, sizeof(value)), "设置连接选项");
        }

        std::wstring ToWide(const std::string& text)
        {
            const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                text.c_str(), -1, nullptr, 0);
            CheckWinHttp(size > 0, "转换更新地址");
            std::wstring converted(size, L'\0');
            CheckWinHttp(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                text.c_str(), -1, converted.data(), size) == size, "转换更新地址");
            converted.pop_back();
            return converted;
        }

        DWORD Remaining(Clock::time_point deadline)
        {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) throw std::runtime_error("GitHub 更新请求超时");
            return static_cast<DWORD>(remaining.count());
        }
    }

    void Fetch(const std::string& url, std::ostream& out, std::size_t limit)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(limit > 1024 * 1024 ? 300 : 30);
        const auto address = ToWide(url);
        URL_COMPONENTS components{};
        components.dwStructSize = sizeof(components);
        components.dwHostNameLength = 1;
        components.dwUrlPathLength = 1;
        components.dwExtraInfoLength = 1;
        components.dwUserNameLength = 1;
        components.dwPasswordLength = 1;
        CheckWinHttp(WinHttpCrackUrl(address.c_str(), 0, ICU_REJECT_USERPWD, &components), "解析更新地址");
        if (components.nScheme != INTERNET_SCHEME_HTTPS || components.dwHostNameLength == 0)
            throw std::runtime_error("GitHub 更新地址必须使用 HTTPS");
        std::wstring host(components.lpszHostName, components.dwHostNameLength);
        std::wstring path = components.dwUrlPathLength
            ? std::wstring(components.lpszUrlPath, components.dwUrlPathLength) : L"/";
        if (components.dwExtraInfoLength)
            path.append(components.lpszExtraInfo, components.dwExtraInfoLength);

        const auto agent = ToWide(std::string("AutoSZUWeb/") + Build::Version);
        const HttpHandle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), WinHttpCloseHandle);
        CheckWinHttp(!!session, "初始化更新连接");
        CheckWinHttp(WinHttpSetTimeouts(session.get(), 10000, 10000, 10000, 10000), "设置连接超时");
        SetOption(session.get(), WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, 5);
        const HttpHandle connection(WinHttpConnect(session.get(), host.c_str(), components.nPort, 0),
            WinHttpCloseHandle);
        CheckWinHttp(!!connection, "连接服务器");
        const HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
        CheckWinHttp(!!request, "创建更新请求");
        SetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY,
            WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP);
        SetOption(request.get(), WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, Remaining(deadline));
        CheckWinHttp(WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS,
            0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0), "发送更新请求");
        CheckWinHttp(WinHttpReceiveResponse(request.get(), nullptr), "接收更新响应");
        DWORD status = 0;
        DWORD length = sizeof(status);
        CheckWinHttp(WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX), "读取响应状态");
        if (status != 200) throw std::runtime_error("GitHub HTTP " + std::to_string(status));

        std::array<char, 16384> buffer{};
        for (;;)
        {
            SetOption(request.get(), WINHTTP_OPTION_RECEIVE_TIMEOUT,
                std::min<DWORD>(10000, Remaining(deadline)));
            DWORD received = 0;
            CheckWinHttp(WinHttpReadData(request.get(), buffer.data(),
                static_cast<DWORD>(buffer.size()), &received), "读取更新数据");
            Remaining(deadline);
            if (received == 0) return;
            if (received > limit) throw std::runtime_error("GitHub 更新响应超过大小限制");
            if (!out.write(buffer.data(), received)) throw std::runtime_error("写入更新数据失败");
            limit -= received;
        }
    }
}
