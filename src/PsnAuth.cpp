#include "PsnAuth.h"
#include "Base64.h"
#include "Json.h"

#include <chiaki/remote/holepunch.h>

namespace vpr {
namespace {
const char* kScope = "psn:clientapp referenceDataService:countryConfig.read pushNotification:webSocket.desktop.connect sessionManager:remotePlaySession.system.update";

std::string basicAuth() {
    std::string raw = std::string(VPR_CLIENT_ID) + ":" + VPR_CLIENT_SECRET;
    return "Basic " + base64Encode(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
}
AuthResult parseTokenResponse(const HttpResponse& r, std::int64_t now) {
    AuthResult out;
    if(!r.error.empty()) { out.error = "network: " + r.error; return out; }
    if(r.status != 200) { out.error = "http " + std::to_string(r.status); return out; }
    JsonDoc doc(r.body);
    if(!doc.ok()) { out.error = "json"; return out; }
    auto access = jsonString(doc.root(), "access_token");
    auto refresh = jsonString(doc.root(), "refresh_token");
    auto expires = jsonInt(doc.root(), "expires_in");
    if(!access || access->empty() || !expires || *expires <= 0) { out.error = "token fields"; return out; }
    out.ok = true;
    out.tokens.access = *access;
    out.tokens.refresh = refresh ? *refresh : std::string();
    out.tokens.expiresAt = now + *expires;
    if(auto sc = jsonString(doc.root(), "scope")) out.grantedScope = *sc;
    return out;
}
Headers formHeaders() { return {{"Authorization", basicAuth()}, {"Content-Type", "application/x-www-form-urlencoded"}}; }
}

// chiaki-ng(qmlbackend psnLoginUrl)처럼 로그인 주소에 클라이언트 duid 를 붙인다.
// 이 값 없이 받은 토큰은 push WebSocket 이 403 으로 거부한다(2026-12-03 집 실측).
std::string clientDuid() {
    char buf[CHIAKI_DUID_STR_SIZE] = {0};
    size_t sz = sizeof(buf);
    if(chiaki_holepunch_generate_client_device_uid(buf, &sz) != CHIAKI_ERR_SUCCESS) return std::string();
    return std::string(buf);
}

std::string loginUrl() {
    return std::string("https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize?service_entity=urn:service-entity:psn&response_type=code&client_id=")
        + VPR_CLIENT_ID + "&redirect_uri=" + kRedirectPage
        + "&scope=psn:clientapp%20referenceDataService:countryConfig.read%20pushNotification:webSocket.desktop.connect%20sessionManager:remotePlaySession.system.update"
        + "&request_locale=en_US&ui=pr&service_logo=ps&layout_type=popup&smcid=remoteplay&prompt=always&PlatformPrivacyWs1=minimal&"
        + "duid=" + clientDuid() + "&";
}

std::optional<std::string> extractAuthCode(const std::string& url) {
    if(url.rfind(kRedirectPage, 0) != 0) return std::nullopt;
    auto q = url.find('?');
    if(q == std::string::npos) return std::nullopt;
    std::size_t pos = q + 1;
    while(pos < url.size()) {
        auto amp = url.find('&', pos);
        auto part = url.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        if(part.rfind("code=", 0) == 0 && part.size() > 5) return part.substr(5);
        if(amp == std::string::npos) break;
        pos = amp + 1;
    }
    return std::nullopt;
}

AuthResult exchangeAuthCode(HttpClient& http, const std::string& redirectUrl, std::int64_t now) {
    auto code = extractAuthCode(redirectUrl);
    if(!code) { AuthResult r; r.error = "redirect url has no code"; return r; }
    std::string body = "grant_type=authorization_code&code=" + *code + "&scope=" + kScope + "&redirect_uri=" + kRedirectPage + "&";
    return parseTokenResponse(http.post(kTokenUrl, formHeaders(), body), now);
}

AuthResult refreshToken(HttpClient& http, const PsnTokens& cur, std::int64_t now, std::int64_t margin) {
    if(cur.expiresAt - now > margin) { AuthResult r; r.ok = true; r.tokens = cur; r.refreshed = false; return r; }
    if(cur.refresh.empty()) { AuthResult r; r.error = "no refresh token; login again"; return r; }
    std::string body = "grant_type=refresh_token&refresh_token=" + cur.refresh + "&scope=" + kScope + "&redirect_uri=" + kRedirectPage + "&";
    auto r = parseTokenResponse(http.post(kTokenUrl, formHeaders(), body), now);
    if(r.ok) { r.refreshed = true; if(r.tokens.refresh.empty()) r.tokens.refresh = cur.refresh; }
    else r.error += "; login again";
    return r;
}
}
