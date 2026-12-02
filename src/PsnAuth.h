#pragma once
#include "Http.h"
#include <cstdint>
#include <optional>
#include <string>

namespace vpr {
inline constexpr const char* kTokenUrl = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token";
inline constexpr const char* kRedirectPage = "https://remoteplay.dl.playstation.net/remoteplay/redirect";

struct PsnTokens {
    std::string access;
    std::string refresh;
    std::int64_t expiresAt = 0; // 유닉스 초
};
struct AuthResult {
    bool ok = false;
    std::string error;
    PsnTokens tokens;
    bool refreshed = false;
    std::string grantedScope; // 토큰 응답의 scope(실제로 받은 권한)
};

// 소니 로그인 페이지 주소(브라우저로 연다)
std::string loginUrl();
// 리다이렉트 URL 의 code 값. 없으면 nullopt
std::optional<std::string> extractAuthCode(const std::string& redirectUrl);
// 리다이렉트 URL → 토큰
AuthResult exchangeAuthCode(HttpClient& http, const std::string& redirectUrl, std::int64_t now);
// 만료까지 marginSec 보다 적게 남았으면 갱신한다
AuthResult refreshToken(HttpClient& http, const PsnTokens& current, std::int64_t now, std::int64_t marginSec = 300);
}
