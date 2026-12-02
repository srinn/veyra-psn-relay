#pragma once
#include <map>
#include <memory>
#include <string>

namespace vpr {
struct HttpResponse { long status = 0; std::string body; std::string error; };
using Headers = std::map<std::string, std::string>;

class HttpClient {
public:
    virtual ~HttpClient() = default;
    virtual HttpResponse post(const std::string& url, const Headers& headers, const std::string& body) = 0;
    virtual HttpResponse get(const std::string& url, const Headers& headers) = 0;
};

// 실제 네트워크(libcurl)
std::unique_ptr<HttpClient> makeCurlHttp();
// 저장된 응답(<dir>/<key>.json, 선택 <key>.status)으로 대신한다
std::unique_ptr<HttpClient> makeFixtureHttp(const std::string& dir);
}
