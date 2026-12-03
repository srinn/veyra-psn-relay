// vpr — Veyra PSN 홀펀칭 중계 도우미
// 출력은 key=value 한 줄씩. 토큰 원문은 절대 출력하지 않는다(길이만).
#include "Http.h"
#include "PsnAccount.h"
#include "PsnAuth.h"
#include "PsnHosts.h"
#include "ProfileWriter.h"
#include "HolepunchLink.h"
#include "PsnRegist.h"
#include "Serve.h"
#include "TokenStore.h"
#include <atomic>
#include <cstdlib>
#include <filesystem>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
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
std::atomic<bool> g_stop{false};
#ifdef _WIN32
BOOL WINAPI onCtrl(DWORD) { g_stop = true; return TRUE; }
#endif
// vpr serve [--dry-run] --access-token T | env VPR_ACCESS_TOKEN, --account-id N, --duid D, [--log-dir DIR] [--run-ms N]
int cmdServe(const Args& a, const char* argv0) {
    ServeOptions o;
    o.dryRun = a.has("dry-run");
    o.autoWait = a.has("auto");
    if(!a.has("no-token")) {
        o.accessToken = a.get("access-token");
        if(o.accessToken.empty()) { const char* e = std::getenv("VPR_ACCESS_TOKEN"); if(e) o.accessToken = e; }
        if(o.accessToken.empty() && o.dryRun) o.accessToken = "fixture-access";
    }
    if(o.accessToken.empty() && !a.has("no-token") && !o.dryRun) {
        TokenStore ts(a.has("token-file") ? std::filesystem::path(a.get("token-file")) : TokenStore::defaultPath());
        std::string err; auto t = ts.load(&err);
        if(!t) return fail("token " + err + " (vpr login-url 로 로그인한 뒤 vpr exchange --redirect URL)");
        if(t->expiresAt - nowSec() < 300) {
            auto h = makeCurlHttp();
            auto rr = refreshToken(*h, *t, nowSec());
            if(!rr.ok) return fail("token refresh " + rr.error);
            if(rr.refreshed) { ts.save(rr.tokens); std::printf("token_refreshed=1\n"); }
            *t = rr.tokens;
        }
        o.accessToken = t->access;
    }
    std::string id = a.get("account-id", o.dryRun ? "1234567890123456789" : "");
    o.haveAccount = parseAccountId(id, o.accountId);
    o.duidHex = a.get("duid");
    if(!o.dryRun && !o.accessToken.empty() && (!o.haveAccount || o.duidHex.empty())) {
        auto h = makeCurlHttp();
        if(!o.haveAccount) {
            auto ar = fetchAccountId(*h, o.accessToken);
            if(!ar.ok) return fail("account " + ar.error);
            for(int i = 0; i < 8; ++i) o.accountId[i] = std::uint8_t(ar.accountId >> (8 * i));
            o.haveAccount = ar.accountId != 0;
        }
        if(o.duidHex.empty()) {
            auto hr = listHosts(*h, o.accessToken);
            if(!hr.ok) return fail("hosts " + hr.error);
            for(auto& x : hr.hosts) if(x.remotePlay) { o.duidHex = x.duid; std::printf("console=%s\n", x.name.c_str()); break; }
            if(o.duidHex.empty() && !hr.hosts.empty()) { o.duidHex = hr.hosts[0].duid; std::printf("console=%s\n", hr.hosts[0].name.c_str()); }
            if(o.duidHex.empty()) return fail("no console on account");
        }
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path exe = fs::absolute(fs::path(argv0), ec);
    o.logDir = a.has("log-dir") ? fs::path(a.get("log-dir")) : exe.parent_path().parent_path() / "logs";
    if(a.has("profile-dir")) o.profileDir = a.get("profile-dir");
    o.runMs = std::stoi(a.get("run-ms", "0"));
    if(a.has("port-base")) { int b = std::stoi(a.get("port-base")); o.ctrlPort = std::uint16_t(b); o.streamPort = std::uint16_t(b + 1); o.senkushaPort = std::uint16_t(b + 2); o.discoveryPort = std::uint16_t(b + 7); }
#ifdef _WIN32
    SetConsoleCtrlHandler(onCtrl, TRUE);
#endif
    return runServe(o, g_stop);
}
}

int main(int argc, char** argv) {
    auto a = parse(argc, argv);
    if(a.cmd == "login-url") { std::printf("%s\n", loginUrl().c_str()); return 0; }
    if(a.cmd == "exchange") {
        auto h = http(a);
        auto r = exchangeAuthCode(*h, a.get("redirect"), nowSec());
        if(!r.ok) return fail(r.error);
        std::printf("access_token_len=%zu refresh_token_len=%zu expires_in=%lld\n", r.tokens.access.size(), r.tokens.refresh.size(), (long long)(r.tokens.expiresAt - nowSec()));
        if(!a.has("fixture") || a.has("token-file")) {
            TokenStore ts(a.has("token-file") ? std::filesystem::path(a.get("token-file")) : TokenStore::defaultPath());
            auto sr = ts.save(r.tokens);
            if(!sr.ok) return fail("token save " + sr.error);
            std::printf("tokens_saved=%s\n", ts.path().string().c_str());
        }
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
    if(a.cmd == "serve") return cmdServe(a, argv[0]);
    std::printf("usage: vpr <login-url|exchange|refresh|account|hosts|profile|link|regist|serve> [--fixture DIR] ...\n");
    return 1;
}
