#pragma once

#include <string>

#include "core.h"

namespace fq {

// 内置 HTTP/HTTPS 客户端（BSD socket + OpenSSL），不依赖系统里的 curl/wget。
// 掌机系统很精简，很可能没有 curl，所以联网必须自带实现。
// extraHeaders 每个头以 "\r\n" 结尾（可以为空）。
// 失败时 err 会带上具体原因（dns / connect / tls / http）。
bool builtinFetch(const std::string& url, const std::string& extraHeaders, int timeoutSec,
                  HttpResult& out, std::string* err);

void httpSetCaFile(const std::string& path);
// 代理（http://host:port 或 host:port）；空串=直连。可在运行时改，下次请求即生效。
void httpSetProxy(const std::string& spec);
// 全局 UA（不同站点要求不同浏览器 UA：拷贝漫画要 Firefox、漫画柜要 Chrome）
void httpSetUserAgent(const std::string& ua);

bool builtinDownload(const std::string& url, const std::string& savePath, int timeoutSec,
                     std::string* err);

// 带自定义头（Referer 等）的下载：漫画柜 CDN 图片需要 Referer
bool builtinDownloadH(const std::string& url, const std::string& savePath,
                      const std::string& extraHeaders, int timeoutSec, std::string* err);

// POST application/json（番茄 web 端进度回写等）
bool builtinPostJson(const std::string& url, const std::string& jsonBody,
                     const std::string& extraHeaders, int timeoutSec, HttpResult& out,
                     std::string* err);

// POST application/x-www-form-urlencoded（登录用）
bool builtinPostForm(const std::string& url, const std::string& formBody,
                     const std::string& extraHeaders, int timeoutSec, HttpResult& out,
                     std::string* err);

}  // namespace fq
