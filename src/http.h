#pragma once

#include <string>
#include <utility>
#include <vector>

namespace wbm {

struct HttpResult {
    bool ok = false;
    int status = 0;
    std::string body;
    std::string error;
    std::string etag;
};

struct HttpOptions {
    std::vector<std::pair<std::string, std::string>> headers;
    std::string userAgent;
    bool followRedirects = true;
};

struct HttpDownloadResult {
    bool ok = false;
    int status = 0;
    unsigned long long bytes = 0;
    std::string error;
};

// 简单 HTTP 客户端（WinHTTP），仅用于访问本机后端
HttpResult httpGet(const std::wstring& url, int timeoutMs);
HttpResult httpPost(const std::wstring& url, const std::string& body,
                    const std::wstring& contentType, int timeoutMs);

// 带自定义请求头（GitHub API 需要 User-Agent 与 Accept）
HttpResult httpGetWith(const std::wstring& url, const HttpOptions& options, int timeoutMs);

// 流式下载到文件（自动跟随重定向）
HttpDownloadResult httpDownloadToFile(const std::wstring& url, const std::wstring& outPath,
                                      const HttpOptions& options, int timeoutMs);

} // namespace wbm
