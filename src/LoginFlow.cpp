#include "LoginFlow.h"
#include "PsnAuth.h"

namespace vpr {
LoginResult LoginFlow::onNavigate(const std::string& url, std::int64_t now) {
    LoginResult r;
    if(url.rfind(kRedirectPage, 0) != 0) return r; // 소니 로그인 화면 등은 그대로 둔다
    if(!extractAuthCode(url)) { r.step = LoginStep::Failed; r.error = "로그인이 취소됐거나 인증 코드가 없습니다."; return r; }
    auto ar = exchangeAuthCode(http_, url, now);
    if(!ar.ok) { r.step = LoginStep::Failed; r.error = "토큰을 받지 못했습니다: " + ar.error; return r; }
    auto sr = store_.save(ar.tokens);
    if(!sr.ok) { r.step = LoginStep::Failed; r.error = "토큰을 저장하지 못했습니다: " + sr.error; return r; }
    r.grantedScope = ar.grantedScope;
    r.step = LoginStep::Done;
    return r;
}
}
