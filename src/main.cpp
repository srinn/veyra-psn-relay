// vpr — Veyra PSN 홀펀칭 중계 도우미
// 출력은 key=value 한 줄씩. 토큰 원문은 절대 출력하지 않는다(길이만).
#include "Http.h"
#include "PsnAccount.h"
#include "PsnAuth.h"
#include "PsnHosts.h"
#include "ProfileWriter.h"
#include "HolepunchLink.h"
#include "PsnRegist.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

using namespace vpr;
namespace {
std::int64_t nowSec() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
struct Args {
    std::string cmd; std::map<std::string, std::string> kv;
    bool has(const char* k) const { return kv.count(k) > 0; }
    std::string get(const char* k, const std::string& d = "") const { auto it = kv.find(k); return it == kv.end() ? d : it->second; }
};
Args parse(int argc, char** argv) {
    Args a; if(argc > 1) a.cmd = argv[1];
    for(int i = 2; i < argc; ++i) {
        std::string k = argv[i];
        if(k.rfind("--", 0) != 0) continue;
        k = k.substr(2);
        if(i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) a.kv[k] = argv[++i]; else a.kv[k] = "1";
    }
    return a;
}
std::unique_ptr<HttpClient> http(const Args& a) { return a.has("fixture") ? makeFixtureHttp(a.get("fixture")) : makeCurlHttp(); }
int fail(const std::string& why) { std::printf("error=%s\n", why.c_str()); return 2; }
// --dry-run 용: 네트워크 없이 고정 응답을 곧바로 준다
struct DryRegist : RegistBackend {
    bool start(const std::array<std::uint8_t, 8>&, RegistDone done) override {
        RegistHostData d; std::memcpy(d.rpRegistKey, "00000000", 8); d.rpKey[0] = 1; std::memcpy(d.nickname, "DRY-PS5", 7);
        done(RegistOutcome::Success, &d); return true;
    }
    void stop() override {}
};
}

int main(int argc, char** argv) {
    auto a = parse(argc, argv);
    if(a.cmd == "login-url") { std::printf("%s\n", loginUrl().c_str()); return 0; }
    if(a.cmd == "exchange") {
        auto h = http(a);
        auto r = exchangeAuthCode(*h, a.get("redirect"), nowSec());
        if(!r.ok) return fail(r.error);
        std::printf("access_token_len=%zu refresh_token_len=%zu expires_in=%lld\n", r.tokens.access.size(), r.tokens.refresh.size(), (long long)(r.tokens.expiresAt - nowSec()));
        return 0;
    }
    if(a.cmd == "refresh") {
        auto h = http(a);
        PsnTokens cur; cur.access = "fixture-access"; cur.refresh = a.get("refresh-token", "fixture-refresh");
        cur.expiresAt = nowSec() + std::stoll(a.get("expires-in", "0"));
        auto r = refreshToken(*h, cur, nowSec());
        if(!r.ok) return fail(r.error);
        std::printf("refreshed=%d expires_in=%lld\n", r.refreshed ? 1 : 0, (long long)(r.tokens.expiresAt - nowSec()));
        return 0;
    }
    if(a.cmd == "account") {
        auto h = http(a);
        auto r = fetchAccountId(*h, a.get("access-token", a.has("fixture") ? "fixture-access" : ""));
        if(!r.ok) return fail(r.error);
        std::printf("account_id_b64=%s\n", r.accountIdBase64.c_str());
        return 0;
    }
    if(a.cmd == "hosts") {
        auto h = http(a);
        auto r = listHosts(*h, a.get("access-token", a.has("fixture") ? "fixture-access" : ""));
        if(!r.ok) return fail(r.error);
        std::printf("hosts=%zu\n", r.hosts.size());
        for(auto& x : r.hosts) std::printf("host name=%s duid=%s remoteplay=%d\n", x.name.c_str(), x.duid.c_str(), x.remotePlay ? 1 : 0);
        return 0;
    }
    if(a.cmd == "profile") {
        // 시험·수동용: 값이 0인 키로 프로필 형식만 쓴다(실제 키는 regist 단계가 채운다)
        VeyraProfile p; p.host = a.get("host", "127.0.0.1");
        std::filesystem::path dir = a.has("dir") ? std::filesystem::path(a.get("dir")) : veyraProfileDirectory();
        auto w = writeVeyraProfile(p, dir);
        if(!w.ok) return fail(w.error);
        std::printf("profile=%s\n", w.path.string().c_str());
        return 0;
    }
    if(a.cmd == "link") {
        LinkOptions o;
        o.accessToken = a.has("no-token") ? "" : a.get("access-token", a.has("dry-run") ? "fixture-access" : "");
        o.duidHex = a.get("duid"); o.dryRun = a.has("dry-run"); o.fixtureDir = a.get("fixture");
        o.timeoutMs = std::stoi(a.get("timeout-ms", "20000"));
        HolepunchLink link;
        auto t0 = std::chrono::steady_clock::now();
        auto r = link.open(o);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if(!r.ok) { std::printf("link=failed stage=%s elapsed_ms=%lld\n", r.stage.c_str(), (long long)ms); return fail(r.error); }
        std::printf("link=%s elapsed_ms=%lld\n", r.stage.c_str(), (long long)ms);
        return 0;
    }
    if(a.cmd == "regist") {
        RegistOptions ro; ro.timeoutMs = std::stoi(a.get("timeout-ms", "15000"));
        if(!a.has("no-account")) {
            std::string id = a.get("account-id", a.has("dry-run") ? "1234567890123456789" : "");
            ro.haveAccount = parseAccountId(id, ro.accountId);
            if(!ro.haveAccount && !id.empty()) return fail("bad account id");
        }
        auto report = [](const RegistResult& r) {
            if(!r.ok) return fail(r.error);
            int klen = 0; while(klen < 16 && r.keys.registKey[klen]) ++klen;
            // 키 값은 출력하지 않는다(길이·종류만)
            std::printf("keys=ok regist_key_len=%d morning_len=16 key_type=%u mac=%s nickname=%s elapsed_ms=%lld\n",
                        klen, r.keys.keyType, r.keys.mac.c_str(), r.keys.nickname.c_str(), r.elapsedMs);
            return 0;
        };
        if(a.has("dry-run")) { DryRegist b; PsnRegist p(b); return report(p.registerOverRudp(ro)); }
        if(!ro.haveAccount) return fail("no account id");
        LinkOptions o;
        o.accessToken = a.get("access-token"); o.duidHex = a.get("duid");
        o.timeoutMs = std::stoi(a.get("link-timeout-ms", "20000"));
        HolepunchLink link;
        auto lr = link.open(o);
        if(!lr.ok) { std::printf("link=failed stage=%s\n", lr.stage.c_str()); return fail(lr.error); }
        auto b = makeChiakiRegistBackend(link.session(), link.rudp());
        PsnRegist p(*b);
        return report(p.registerOverRudp(ro));
    }
    std::printf("usage: vpr <login-url|exchange|refresh|account|hosts|profile|link|regist> [--fixture DIR] ...\n");
    return 1;
}
