#include "LivePrep.h"
#include "Http.h"
#include "PsnAccount.h"
#include "PsnAuth.h"
#include "PsnRegist.h"
#include "TokenStore.h"
#include <chrono>

namespace vpr {
namespace {
std::int64_t nowSec() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
// 저장된 토큰을 읽고 필요하면 갱신해 다시 저장한다
std::string loadFreshToken(const std::filesystem::path& tokenFile, std::string& access) {
    TokenStore ts(tokenFile);
    std::string err; auto t = ts.load(&err);
    if(!t) return "token " + err;
    if(t->expiresAt - nowSec() < 300) {
        auto h = makeCurlHttp();
        auto rr = refreshToken(*h, *t, nowSec());
        if(!rr.ok) return "token refresh " + rr.error;
        if(rr.refreshed) ts.save(rr.tokens);
        *t = rr.tokens;
    }
    access = t->access;
    return {};
}
}

bool haveSavedLogin(const std::filesystem::path& tokenFile) { return TokenStore(tokenFile).load().has_value(); }

std::string prepareLiveOptions(ServeOptions& o, const std::filesystem::path& tokenFile) {
    if(o.dryRun) return {};
    if(o.accessToken.empty()) { auto e = loadFreshToken(tokenFile, o.accessToken); if(!e.empty()) return e; }
    if(o.haveAccount && !o.duidHex.empty()) return {};
    auto h = makeCurlHttp();
    if(!o.haveAccount) {
        auto ar = fetchAccountId(*h, o.accessToken);
        if(!ar.ok) return "account " + ar.error;
        for(int i = 0; i < 8; ++i) o.accountId[i] = std::uint8_t(ar.accountId >> (8 * i));
        o.haveAccount = ar.accountId != 0;
    }
    if(o.duidHex.empty()) {
        auto hr = listHosts(*h, o.accessToken);
        if(!hr.ok) return "hosts " + hr.error;
        for(auto& x : hr.hosts) if(x.remotePlay) { o.duidHex = x.duid; break; }
        if(o.duidHex.empty() && !hr.hosts.empty()) o.duidHex = hr.hosts[0].duid;
        if(o.duidHex.empty()) return "no console on account";
    }
    return {};
}

bool fetchConsoles(const std::filesystem::path& tokenFile, std::vector<PsnHost>& out, std::string& err) {
    std::string access;
    err = loadFreshToken(tokenFile, access);
    if(!err.empty()) return false;
    auto h = makeCurlHttp();
    auto hr = listHosts(*h, access);
    if(!hr.ok) { err = hr.error; return false; }
    out = hr.hosts;
    return true;
}
}
