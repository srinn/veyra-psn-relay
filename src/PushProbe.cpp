#include "PushProbe.h"
#include "Json.h"
#include <curl/curl.h>
#include <cctype>
#include <vector>

namespace vpr {
namespace {
size_t collect(char* p, size_t s, size_t n, void* u) { auto* out = static_cast<std::string*>(u); if(out->size() < 4096) out->append(p, s * n); return s * n; }
std::string clean(std::string s, size_t max = 400) {
    for(auto& c : s) { unsigned char u = static_cast<unsigned char>(c); if(u < 0x20 || u >= 0x7f) c = ' '; }
    std::string low(s); for(auto& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    if(low.find("bearer") != std::string::npos || low.find("set-cookie") != std::string::npos) return "[가림]";
    if(s.size() > max) s = s.substr(0, max) + "...";
    return s;
}
struct Result { long code = 0; CURLcode rc = CURLE_OK; std::string headers, body; };
Result request(const std::string& url, const std::vector<std::string>& hdrs, bool ws, bool http11) {
    Result r;
    CURL* c = curl_easy_init();
    if(!c) { r.rc = CURLE_FAILED_INIT; return r; }
    curl_slist* list = nullptr;
    for(auto& h : hdrs) list = curl_slist_append(list, h.c_str());
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &r.headers);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &r.body);
    if(http11) curl_easy_setopt(c, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    if(ws) curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 2L);
    r.rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.code);
    curl_slist_free_all(list);
    curl_easy_cleanup(c);
    return r;
}
void report(const std::function<void(const std::string&)>& log, const char* name, const Result& r) {
    log(std::string("probe ") + name + " code=" + std::to_string(r.code) + " curl=" + curl_easy_strerror(r.rc));
    std::string line;
    for(char ch : r.headers) {
        if(ch == '\n') { auto t = clean(line, 300); if(!t.empty() && t != " ") log(std::string("probe ") + name + " hdr " + t); line.clear(); }
        else if(ch != '\r') line += ch;
    }
    if(!r.body.empty()) log(std::string("probe ") + name + " body " + clean(r.body));
}
}

void probePushWebSocket(const std::string& token, const std::function<void(const std::string&)>& log) {
    curl_version_info_data* vi = curl_version_info(CURLVERSION_NOW);
    std::string protos; for(auto p = vi->protocols; p && *p; ++p) { protos += *p; protos += ','; }
    log(std::string("probe curl ") + vi->version + " ssl=" + (vi->ssl_version ? vi->ssl_version : "-") + " protocols=" + protos);
    std::string auth = "Authorization: Bearer " + token;
    auto fq = request("https://mobile-pushcl.np.communication.playstation.net/np/serveraddr?version=2.1&fields=keepAliveStatus&keepAliveStatusType=3",
                      {auth}, false, false);
    report(log, "serveraddr", fq);
    JsonDoc doc(fq.body);
    auto fqdn = doc.ok() ? jsonString(doc.root(), "fqdn") : std::nullopt;
    if(!fqdn) { log("probe fqdn 없음 — 중단"); return; }
    std::string wsUrl = "wss://" + *fqdn + "/np/pushNotification";
    std::vector<std::string> chiakiHdrs = {auth, "Sec-WebSocket-Protocol: np-pushpacket", "User-Agent: WebSocket++/0.8.2",
        "X-PSN-APP-TYPE: REMOTE_PLAY", "X-PSN-APP-VER: RemotePlay/1.0", "X-PSN-KEEP-ALIVE-STATUS-TYPE: 3",
        "X-PSN-OS-VER: Windows/10.0", "X-PSN-PROTOCOL-VERSION: 2.1", "X-PSN-RECONNECTION: false"};
    report(log, "A_chiaki", request(wsUrl, chiakiHdrs, true, false));
    report(log, "B_http11", request(wsUrl, chiakiHdrs, true, true));
    auto noProto = chiakiHdrs; noProto.erase(noProto.begin() + 1);
    report(log, "C_noproto", request(wsUrl, noProto, true, true));
    // 일반 HTTPS 로 같은 주소: 거부 사유가 본문에 오는지 본다
    report(log, "D_https", request("https://" + *fqdn + "/np/pushNotification", chiakiHdrs, false, true));
}
}
