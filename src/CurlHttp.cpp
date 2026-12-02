#include "Http.h"
#include <curl/curl.h>

namespace vpr {
namespace {
size_t onData(char* p, size_t s, size_t n, void* u) { static_cast<std::string*>(u)->append(p, s * n); return s * n; }

class CurlHttp final : public HttpClient {
public:
    CurlHttp() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    HttpResponse post(const std::string& url, const Headers& h, const std::string& body) override { return run(url, h, &body); }
    HttpResponse get(const std::string& url, const Headers& h) override { return run(url, h, nullptr); }
private:
    HttpResponse run(const std::string& url, const Headers& h, const std::string* body) {
        HttpResponse r;
        CURL* c = curl_easy_init();
        if(!c) { r.error = "curl_easy_init"; return r; }
        curl_slist* list = nullptr;
        for(auto& [k, v] : h) list = curl_slist_append(list, (k + ": " + v).c_str());
        curl_easy_setopt(c, CURLOPT_URL, url.c_str());
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &r.body);
        if(body) { curl_easy_setopt(c, CURLOPT_POST, 1L); curl_easy_setopt(c, CURLOPT_POSTFIELDS, body->c_str()); curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)body->size()); }
        CURLcode rc = curl_easy_perform(c);
        if(rc != CURLE_OK) r.error = curl_easy_strerror(rc);
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.status);
        curl_slist_free_all(list);
        curl_easy_cleanup(c);
        return r;
    }
};
}
std::unique_ptr<HttpClient> makeCurlHttp() { return std::make_unique<CurlHttp>(); }
}
