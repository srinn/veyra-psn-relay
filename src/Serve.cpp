#include "Serve.h"
#include "ChiakiLogSink.h"
#include "PushProbe.h"
#include "CtrlBridge.h"
#include "DataBridge.h"
#include "DiscoveryEmu.h"
#include "HolepunchLink.h"
#include "ProfileWriter.h"
#include "PsnRegist.h"
#include "RudpCtrlTransport.h"
#include <chiaki/remote/holepunch.h>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#define VPR_CLOSE closesocket
#else
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#define VPR_CLOSE close
#define INVALID_SOCKET (-1)
#endif

namespace vpr {
namespace {
class Log {
public:
    std::function<void(const std::string&)> cb;
    explicit Log(const std::filesystem::path& dir) {
        std::error_code ec; std::filesystem::create_directories(dir, ec);
        auto path = dir / "vpr.log";
        bool fresh = !std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) == 0;
        f_.open(path, std::ios::app | std::ios::binary);
        if(fresh && f_) f_ << "\xEF\xBB\xBF";
    }
    void line(const char* fmt, ...) {
        char msg[1024];
        va_list ap; va_start(ap, fmt); std::vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
        auto t = std::time(nullptr); std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char ts[16]; std::strftime(ts, sizeof ts, "%H:%M:%S", &tm);
        std::lock_guard<std::mutex> l(mu_);
        std::printf("%s\n", msg); std::fflush(stdout);
        if(f_) { f_ << ts << ' ' << msg << "\r\n"; f_.flush(); }
        if(cb) cb(msg);
    }
private:
    std::ofstream f_; std::mutex mu_;
};
bool portFree(const std::string& ip, std::uint16_t port, bool tcp) {
    vpr_sock s = socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, tcp ? IPPROTO_TCP : IPPROTO_UDP);
    if(s == INVALID_SOCKET) return false;
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port); inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
#ifdef _WIN32
    BOOL ex = TRUE; setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&ex), sizeof ex);
#endif
    bool ok = bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
    VPR_CLOSE(s);
    return ok;
}
// dry-run 용 PS5 흉내: HTTP 에는 200 을, 그 밖에는 조용히
class DryTransport : public CtrlTransport {
public:
    bool send(CtrlKind k, const std::uint8_t*, std::size_t) override {
        if(k == CtrlKind::SessionHttp || k == CtrlKind::CtrlHttp) {
            std::lock_guard<std::mutex> l(mu_); pending_ += "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
        }
        return true;
    }
    int recv(std::uint8_t* b, std::size_t cap, int ms) override {
        { std::lock_guard<std::mutex> l(mu_);
          if(!pending_.empty()) { std::size_t n = std::min(cap, pending_.size()); std::memcpy(b, pending_.data(), n); pending_.erase(0, n); return int(n); } }
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(ms, 20)));
        return 0;
    }
private:
    std::mutex mu_; std::string pending_;
};
struct DryRegistBackend : RegistBackend {
    bool start(const std::array<std::uint8_t, 8>&, RegistDone done) override {
        RegistHostData d; std::memcpy(d.rpRegistKey, "00000000", 8); d.rpKey[0] = 1;
        const std::uint8_t mac[6] = {0x02, 0, 0, 0, 0, 0x01}; std::memcpy(d.serverMac, mac, 6);
        std::memcpy(d.nickname, "DRY-PS5", 7);
        done(RegistOutcome::Success, &d); return true;
    }
    void stop() override {}
};
}

int runServe(const ServeOptions& in, std::atomic<bool>& stop) {
    ServeOptions o = in;
#ifdef _WIN32
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
#endif
    Log log(o.logDir);
    log.cb = o.onLine;
    // chiaki 내부 로그도 같은 로그로(창 앱에는 표준출력이 없다). 끝날 때 떼어 낸다
    std::atomic<bool> pushRejected{false};
    setChiakiLogSink([&log, &pushRejected, &stop](const std::string& l) {
        // 거부되면 45초를 기다릴 필요가 없다 — 링크 대기를 바로 끊는다
        if(l.find("push notification WebSocket") != std::string::npos && l.find("HTTP code 403") != std::string::npos) { pushRejected = true; stop = true; }
        log.line("chiaki %s", l.c_str());
    });
    struct SinkGuard { ~SinkGuard() { setChiakiLogSink({}); } } sinkGuard;
    auto t0 = std::chrono::steady_clock::now();
    auto fail = [&](const std::string& why) { log.line("error=%s", why.c_str()); return 2; };
    if(o.prepare) {
        log.line("serve=start dry_run=%d token_len=%zu", o.dryRun ? 1 : 0, o.accessToken.size());
        auto e = o.prepare(o);
        if(!e.empty()) return fail(e);
        log.line("prepared token_len=%zu account=%d duid_len=%zu", o.accessToken.size(), o.haveAccount ? 1 : 0, o.duidHex.size());
    } else
    log.line("serve=start dry_run=%d token_len=%zu", o.dryRun ? 1 : 0, o.accessToken.size());
    if(o.accessToken.empty()) return fail("no access token");
    if(!o.haveAccount) return fail("no account id");
    if(!o.dryRun && o.duidHex.empty()) return fail("no duid");
    // 포트를 먼저 확인한다(무엇이 막혔는지 바로 알 수 있게)
    struct P { std::uint16_t port; bool tcp; const char* name; } ports[] = {
        {o.ctrlPort, true, "ctrl"}, {o.streamPort, false, "stream"}, {o.senkushaPort, false, "senkusha"}, {o.discoveryPort, false, "discovery"}};
    for(auto& p : ports) if(!portFree(o.bindIp, p.port, p.tcp)) return fail(std::string("port busy ") + p.name + " " + std::to_string(p.port));

    // 1) 링크
    std::unique_ptr<HolepunchLink> link;
    if(!o.dryRun) {
        link = std::make_unique<HolepunchLink>();
        LinkOptions lo; lo.accessToken = o.accessToken; lo.duidHex = o.duidHex; lo.timeoutMs = o.linkTimeoutMs;
        lo.onStep = [&log](const char* st) { log.line("link=step %s", st); };
        lo.cancel = &stop;
        auto lr = link->open(lo);
        if(!lr.ok && pushRejected) {
            log.line("link=failed stage=%s", lr.stage.c_str());
            log.line("probe 시작 — PSN 알림 서버 거부 사유를 확인한다");
            probePushWebSocket(o.accessToken, [&log](const std::string& l) { log.line("%s", l.c_str()); });
            return fail("psn push rejected 403");
        }
        if(!lr.ok && lr.error == "canceled") { log.line("serve=stopped"); return 0; }
        if(!lr.ok) { log.line("link=failed stage=%s", lr.stage.c_str()); return fail(lr.error); }
    }
    log.line("link=open");
    // 2) 재등록
    std::unique_ptr<RegistBackend> rb = o.dryRun ? std::unique_ptr<RegistBackend>(new DryRegistBackend)
                                                 : makeChiakiRegistBackend(link->session(), link->rudp());
    RegistOptions ro; ro.accountId = o.accountId; ro.haveAccount = o.haveAccount; ro.timeoutMs = o.registTimeoutMs;
    auto rr = PsnRegist(*rb).registerOverRudp(ro);
    if(!rr.ok) return fail(rr.error);
    log.line("regist=ok key_type=%u mac=%s nickname=%s elapsed_ms=%lld", rr.keys.keyType, rr.keys.mac.c_str(), rr.keys.nickname.c_str(), rr.elapsedMs);
    // 3) Veyra 프로필(127.0.0.1 → 이 중계)
    VeyraProfile vp; vp.host = o.bindIp; vp.accountId = o.accountId;
    vp.registrationKey = rr.keys.registKey; vp.sessionKey = rr.keys.morning; vp.consoleId = rr.keys.mac;
    auto pdir = !o.profileDir.empty() ? o.profileDir : (o.dryRun ? o.logDir / "profile_dry" : veyraProfileDirectory());
    // 중계 프로필은 콘솔마다 하나만 둔다(실행마다 새 파일이 쌓이면 Veyra 가 옛 키를 고를 수 있다)
    std::string pid = "7670720000000000" "0000" + (rr.keys.mac.size() == 12 ? rr.keys.mac : std::string("000000000000"));
    {
        std::error_code ec; int removed = 0;
        for(auto& ent : std::filesystem::directory_iterator(pdir, ec)) {
            if(ent.path().extension() != ".dat" || ent.path().stem().string() == pid) continue;
            auto old = readVeyraProfile(ent.path());
            if(old && old->host == vp.host && old->consoleId == vp.consoleId) { std::filesystem::remove(ent.path(), ec); if(!ec) ++removed; }
        }
        if(removed) log.line("profile_cleanup removed=%d", removed);
    }
    auto pw = writeVeyraProfile(vp, pdir, pid);
    if(!pw.ok) return fail("profile " + pw.error);
    log.line("profile=%s", pw.path.filename().string().c_str());

    // 4) ctrl 중계
    std::unique_ptr<CtrlTransport> tr = o.dryRun ? std::unique_ptr<CtrlTransport>(new DryTransport)
                                                 : std::unique_ptr<CtrlTransport>(new RudpCtrlTransport(link->rudp()));
    if(!o.dryRun) {
        // chiaki session.c 처럼 Host 는 PS5 선택 주소:ctrl 포트, RP-Registkey 는 이번 재등록 키
        char psIp[256] = {0};
        chiaki_get_ps_selected_addr(link->session(), psIp);
        unsigned psPort = chiaki_get_ps_ctrl_port(link->session());
        std::string keyHex; static const char* hx = "0123456789abcdef";
        for(auto b : rr.keys.registKey) { if(!b) break; keyHex.push_back(hx[b >> 4]); keyHex.push_back(hx[b & 15]); }
        auto* rt = static_cast<RudpCtrlTransport*>(tr.get());
        rt->setSessionRewrite(std::string(psIp) + ":" + std::to_string(psPort), keyHex);
        log.line("rewrite host=%s:%u key_len=%zu", psIp, psPort, keyHex.size());
    }
    CtrlBridge ctrl(*tr, o.bindIp, o.ctrlPort);
    if(!ctrl.ok()) return fail("ctrl bind");
    // 5) 탐색 흉내(링크가 열려 있으니 깨어 있음으로 답한다)
    DiscoveryInfo di; di.hostId = rr.keys.mac; di.hostName = rr.keys.nickname.empty() ? "PS5" : rr.keys.nickname;
    DiscoveryEmu disc(di, [] { return ConsoleState::Ready; }, [&](std::uint64_t) { log.line("wake=psn link_open=1"); }, o.bindIp, o.discoveryPort);
    if(!disc.ok()) return fail("discovery bind");
    std::thread tCtrl([&] { ctrl.pump(stop); });
    std::thread tDisc([&] { disc.pump(stop); });
    log.line("serve=ready ctrl=%u stream=%u senkusha=%u discovery=%u", o.ctrlPort, o.streamPort, o.senkushaPort, o.discoveryPort);

    // 6) 데이터 중계: ctrl 이 열린 뒤 DATA 구멍을 뚫고 붙인다
    std::unique_ptr<DataBridge> data; std::thread tData;
    vpr_sock dryRemote = INVALID_SOCKET;
    std::atomic<bool> streamSeen{false};
    std::uint64_t downAtStream = 0; bool runningLogged = false;
    auto lastStats = std::chrono::steady_clock::now();
    int rc = 0;
    while(!stop.load()) {
        if(o.runMs > 0 && std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(o.runMs)) break;
        if(!data && (o.dryRun || ctrl.stats().ctrlReqs.load() > 0)) {
            sockaddr_in peer{}; vpr_sock remote = INVALID_SOCKET;
            if(o.dryRun) {
                dryRemote = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                sockaddr_in a{}; a.sin_family = AF_INET; inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
                bind(dryRemote, reinterpret_cast<sockaddr*>(&a), sizeof a);
                remote = dryRemote; peer = a; peer.sin_port = htons(9);
            } else {
                if(!link->punchData()) { rc = fail("data punch"); break; }
                chiaki_socket_t* hs = chiaki_get_holepunch_sock(link->session(), CHIAKI_HOLEPUNCH_PORT_TYPE_DATA);
                if(!hs) { rc = fail("data sock"); break; }
                remote = vpr_sock(*hs);
                socklen_t pl = sizeof peer;
                if(getpeername(remote, reinterpret_cast<sockaddr*>(&peer), &pl) != 0) { rc = fail("data peer"); break; }
            }
            data = std::make_unique<DataBridge>(remote, peer, o.bindIp, o.streamPort, o.senkushaPort);
            if(!data->ok()) { rc = fail("data bind"); break; }
            data->setStreamStartHook([&] { ctrl.notifyStreamStart(); streamSeen = true; });
            tData = std::thread([&] { data->pump(stop); });
            log.line("data=open");
        }
        if(data && streamSeen && !runningLogged) {
            if(downAtStream == 0) downAtStream = data->stats().down + 1;
            else if(data->stats().down >= downAtStream) { log.line("stream=running"); runningLogged = true; }
        }
        if(data && std::chrono::steady_clock::now() - lastStats >= std::chrono::seconds(10)) {
            lastStats = std::chrono::steady_clock::now();
            log.line("stats up=%llu down=%llu dropped=%llu",
                     (unsigned long long)data->stats().up, (unsigned long long)data->stats().down, (unsigned long long)data->stats().dropped);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    stop = true;
    if(tData.joinable()) tData.join();
    tCtrl.join(); tDisc.join();
    if(data) {
        double p50, p99; percentilesUs(data->stats().forwardNs, p50, p99);
        log.line("stats_final up=%llu down=%llu dropped=%llu forward_p50_us=%.1f forward_p99_us=%.1f",
                 (unsigned long long)data->stats().up, (unsigned long long)data->stats().down, (unsigned long long)data->stats().dropped, p50, p99);
    }
    if(dryRemote != INVALID_SOCKET) VPR_CLOSE(dryRemote);
    log.line("serve=stopped");
    return rc;
}
}
