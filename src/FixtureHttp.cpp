#include "Http.h"
#include <fstream>
#include <sstream>

namespace vpr {
namespace {
std::string readFile(const std::string& path, bool& ok) {
    std::ifstream f(path, std::ios::binary); ok = static_cast<bool>(f);
    std::stringstream s; s << f.rdbuf(); return s.str();
}
std::string keyFor(const std::string& url, const std::string* body) {
    if(url.find("cloudAssistedNavigation/v2/users/me/clients") != std::string::npos) return "hosts";
    if(url.find("/oauth/token") != std::string::npos) {
        if(!body) return "account";
        if(body->find("grant_type=refresh_token") != std::string::npos) return "refresh";
        return "token";
    }
    if(url.find("remotePlaySessions") != std::string::npos) return "session";
    return "unknown";
}
class FixtureHttp final : public HttpClient {
public:
    explicit FixtureHttp(std::string dir) : dir_(std::move(dir)) {}
    HttpResponse post(const std::string& url, const Headers&, const std::string& body) override { return load(keyFor(url, &body)); }
    HttpResponse get(const std::string& url, const Headers&) override { return load(keyFor(url, nullptr)); }
private:
    HttpResponse load(const std::string& key) {
        HttpResponse r; bool ok = false;
        r.body = readFile(dir_ + "/" + key + ".json", ok);
        if(!ok) { r.error = "fixture missing: " + key; return r; }
        bool sok = false; auto st = readFile(dir_ + "/" + key + ".status", sok);
        r.status = sok ? std::stol(st) : 200;
        return r;
    }
    std::string dir_;
};
}
std::unique_ptr<HttpClient> makeFixtureHttp(const std::string& dir) { return std::make_unique<FixtureHttp>(dir); }
}
