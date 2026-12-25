#include "http.h"
#include "util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <winhttp.h>

namespace wbm {

namespace {

struct ParsedUrl {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = false;
    bool ok = false;
};

ParsedUrl parseUrl(const std::wstring& url) {
    ParsedUrl result;
    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);

    wchar_t host[256] = {0};
    wchar_t path[4096] = {0};
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(sizeof(host) / sizeof(host[0]));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return result;
    }
    result.host = host;
    result.path = (path[0] != L'\0') ? path : L"/";
    result.port = uc.nPort;
    result.secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    result.ok = !result.host.empty();
    return result;
}

std::string lastErrorText(const char* stage) {
    DWORD err = GetLastError();
    std::string msg = stage;
    msg += "，错误码 ";
    msg += std::to_string(static_cast<unsigned long>(err));
    return msg;
}

class WinHttpHandles {
public:
    ~WinHttpHandles() {
        if (request) WinHttpCloseHandle(request);
        if (connection) WinHttpCloseHandle(connection);
        if (session) WinHttpCloseHandle(session);
    }
    HINTERNET session = nullptr;
    HINTERNET connection = nullptr;
    HINTERNET request = nullptr;
};

std::wstring buildHeaderBlock(const HttpOptions& options) {
    std::wstring headers;
    if (!options.userAgent.empty()) {
        headers += L"User-Agent: " + widen(options.userAgent) + L"\r\n";
    }
    for (const auto& header : options.headers) {
        headers += widen(header.first) + L": " + widen(header.second) + L"\r\n";
    }
    return headers;
}

// 打开已发送（或已就绪发送）的请求，成功返回 true
bool prepareRequest(const wchar_t* method, const std::wstring& url, const HttpOptions& options,
                    int timeoutMs, WinHttpHandles& handles, HttpResult& result,
                    const std::string& body, const std::wstring& contentType) {
    const ParsedUrl parsed = parseUrl(url);
    if (!parsed.ok) {
        result.error = "无法解析 URL";
        return false;
    }

    // 对 https 使用系统代理配置，本机 http（测试/后端）直连
    handles.session = WinHttpOpen(
        L"WebsiteBlockerManager/0.0.1",
        parsed.secure ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!handles.session) {
        result.error = lastErrorText("WinHttpOpen 失败");
        return false;
    }

    if (options.followRedirects) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(handles.session, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }

    int connectTimeout = timeoutMs < 10000 ? timeoutMs : 10000;
    WinHttpSetTimeouts(handles.session, connectTimeout, connectTimeout, timeoutMs, timeoutMs);

    handles.connection = WinHttpConnect(handles.session, parsed.host.c_str(), parsed.port, 0);
    if (!handles.connection) {
        result.error = lastErrorText("WinHttpConnect 失败");
        return false;
    }

    handles.request = WinHttpOpenRequest(
        handles.connection, method, parsed.path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        parsed.secure ? WINHTTP_FLAG_SECURE : 0);
    if (!handles.request) {
        result.error = lastErrorText("WinHttpOpenRequest 失败");
        return false;
    }

    std::wstring headers = buildHeaderBlock(options);
    if (!contentType.empty()) {
        headers += L"Content-Type: " + contentType + L"\r\n";
    }

    if (!WinHttpSendRequest(
            handles.request,
            headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
            headers.empty() ? 0 : static_cast<DWORD>(headers.size()),
            body.empty() ? nullptr : const_cast<char*>(body.data()),
            static_cast<DWORD>(body.size()),
            static_cast<DWORD>(body.size()),
            0)) {
        result.error = lastErrorText("WinHttpSendRequest 失败");
        return false;
    }

    if (!WinHttpReceiveResponse(handles.request, nullptr)) {
        result.error = lastErrorText("WinHttpReceiveResponse 失败");
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (WinHttpQueryHeaders(handles.request,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                            WINHTTP_NO_HEADER_INDEX)) {
        result.status = static_cast<int>(statusCode);
    }

    wchar_t etag[512] = {0};
    DWORD etagSize = sizeof(etag);
    if (WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_ETAG,
                            WINHTTP_HEADER_NAME_BY_INDEX, etag, &etagSize,
                            WINHTTP_NO_HEADER_INDEX)) {
        result.etag = narrow(std::wstring(etag));
    }
    return true;
}

HttpResult request(const wchar_t* method, const std::wstring& url, const HttpOptions& options,
                   const std::string& body, const std::wstring& contentType, int timeoutMs) {
    HttpResult result;
    WinHttpHandles handles;
    if (!prepareRequest(method, url, options, timeoutMs, handles, result, body, contentType)) {
        return result;
    }

    DWORD available = 0;
    while (WinHttpQueryDataAvailable(handles.request, &available) && available > 0) {
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(handles.request, &chunk[0], available, &read) || read == 0) {
            break;
        }
        chunk.resize(read);
        result.body += chunk;
    }

    result.ok = true;
    return result;
}

} // namespace

HttpResult httpGet(const std::wstring& url, int timeoutMs) {
    HttpOptions options;
    options.followRedirects = false;
    return request(L"GET", url, options, std::string(), std::wstring(), timeoutMs);
}

HttpResult httpPost(const std::wstring& url, const std::string& body,
                    const std::wstring& contentType, int timeoutMs) {
    HttpOptions options;
    options.followRedirects = false;
    return request(L"POST", url, options, body, contentType, timeoutMs);
}

HttpResult httpGetWith(const std::wstring& url, const HttpOptions& options, int timeoutMs) {
    return request(L"GET", url, options, std::string(), std::wstring(), timeoutMs);
}

HttpDownloadResult httpDownloadToFile(const std::wstring& url, const std::wstring& outPath,
                                      const HttpOptions& options, int timeoutMs) {
    HttpDownloadResult result;

    HANDLE file = CreateFileW(outPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        result.error = "无法创建下载文件，错误码 " + std::to_string(GetLastError());
        return result;
    }

    HttpResult response;
    WinHttpHandles handles;
    if (!prepareRequest(L"GET", url, options, timeoutMs, handles, response, std::string(),
                        std::wstring())) {
        CloseHandle(file);
        DeleteFileW(outPath.c_str());
        result.error = response.error;
        return result;
    }

    result.status = response.status;
    if (response.status < 200 || response.status >= 300) {
        CloseHandle(file);
        DeleteFileW(outPath.c_str());
        result.error = "下载失败，HTTP 状态 " + std::to_string(response.status);
        return result;
    }

    DWORD available = 0;
    while (WinHttpQueryDataAvailable(handles.request, &available) && available > 0) {
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(handles.request, &chunk[0], available, &read) || read == 0) {
            break;
        }
        DWORD written = 0;
        if (!WriteFile(file, chunk.data(), read, &written, nullptr) || written != read) {
            CloseHandle(file);
            DeleteFileW(outPath.c_str());
            result.error = "写入下载文件失败，错误码 " + std::to_string(GetLastError());
            return result;
        }
        result.bytes += read;
    }

    CloseHandle(file);
    result.ok = true;
    return result;
}

} // namespace wbm
