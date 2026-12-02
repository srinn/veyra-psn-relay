#pragma once
// 앱 안 WebView2 로그인 창의 탐색 주소를 지켜보다가 리다이렉트 페이지에 닿으면
// code 를 뽑아 토큰으로 바꾸고 TokenStore 에 저장한다(사용자가 주소를 복사할 필요 없음).
#include "Http.h"
#include "TokenStore.h"
#include <cstdint>
#include <string>

namespace vpr {
enum class LoginStep { Continue, Done, Failed };
struct LoginResult { LoginStep step = LoginStep::Continue; std::string error; std::string grantedScope; };

class LoginFlow {
public:
    LoginFlow(HttpClient& http, TokenStore store) : http_(http), store_(std::move(store)) {}
    // 탐색할 때마다 부른다. Continue 면 그대로 두고, Done/Failed 면 로그인 창을 닫는다
    LoginResult onNavigate(const std::string& url, std::int64_t now);
private:
    HttpClient& http_;
    TokenStore store_;
};
}
