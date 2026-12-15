#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"

/*
 * HTTP 是 AI 与网络能力的唯一出站通道，集中在 platform 层实现（WinHTTP）。
 * 约束：
 *   - Send 是阻塞调用，只能在 worker 线程使用，UI 线程不得直接调用；
 *   - 传输失败与超时统一映射为 SPOT_ERR_IO（http_status 为 0），调用方靠 http_status 区分；
 *   - 取消通过关闭会话句柄实现，最迟在下一次网络往返后返回 SPOT_ERR_CANCELLED；
 *   - 响应体有上限，超出返回 SPOT_ERR_BUFFER_TOO_SMALL，不做静默截断。
 */
namespace spot::platform {

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::chrono::milliseconds timeout{30000};

    /*
     * 非空时把响应体直接写入该文件（覆盖），body 保持为空。
     * 用于下载安装包这类超过内存上限的文件；失败会删掉半成品。
     */
    std::filesystem::path download_path;
    std::size_t max_download_bytes = 512u * 1024u * 1024u;
};

struct HttpResponse {
    spot_status status = SPOT_ERR_INTERNAL;
    int http_status = 0;
    std::string body;
};

class HttpClient {
  public:
    virtual ~HttpClient() = default;

    /* cancel 可为空；请求体与响应体均为 UTF-8。 */
    virtual HttpResponse Send(const HttpRequest& request, const interop::CancelSource* cancel) = 0;
};

std::unique_ptr<HttpClient> MakeWinHttpClient();

} // namespace spot::platform
