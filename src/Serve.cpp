#include <cstdlib>
#include <sstream>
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
#include <condition_variable>
#include <chiaki/session.h>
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

// ── 진단: chiaki-ng 원본 세션 흐름(자체 regist → 세션 요청 → ctrl → data 펀칭 → 스트림)을 그대로 돌린다.
//    로그 폴더에 native_test 파일이 있을 때만. Veyra 중계와 비교해 어디서 갈리는지 보려는 것이다.
namespace {
void closesocket_compat(vpr_sock s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}
struct NativeCtx { Log* log = nullptr; std::mutex mu; std::condition_variable cv; bool quit = false; bool connected = false; };
void nativeEvent(ChiakiEvent* e, void* user) {
    auto* c = static_cast<NativeCtx*>(user);
    switch(e->type) {
    case CHIAKI_EVENT_CONNECTED:
        c->log->line("native event=connected");
        { std::lock_guard<std::mutex> l(c->mu); c->connected = true; } c->cv.notify_all(); break;
    case CHIAKI_EVENT_QUIT:
        c->log->line("native event=quit reason=%s detail=%s", chiaki_quit_reason_string(e->quit.reason), e->quit.reason_str ? e->quit.reason_str : "");
        { std::lock_guard<std::mutex> l(c->mu); c->quit = true; } c->cv.notify_all(); break;
    case CHIAKI_EVENT_HOLEPUNCH:
        c->log->line("native event=holepunch finished=%d", e->data_holepunch.finished ? 1 : 0); break;
    case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
        c->log->line("native event=login_pin_request"); break;
    default:
        c->log->line("native event=%d", int(e->type)); break;
    }
}
int runNativeProbe(HolepunchLink& link, const ServeOptions& o, Log& log, std::atomic<bool>& stop) {
    ChiakiConnectInfo ci; std::memset(&ci, 0, sizeof ci);
    ci.ps5 = true; ci.host = "127.0.0.1";
    // native_test 파일 내용으로 Veyra 와 같은 조건을 재현한다: 1080p · 60fps · br=15000 · ds(DualSense 기능) · h265
    std::string opt;
    { std::ifstream nf(o.logDir / "native_test"); std::stringstream ss; ss << nf.rdbuf(); opt = ss.str(); }
    auto has = [&opt](const char* k) { return opt.find(k) != std::string::npos; };
    chiaki_connect_video_profile_preset(&ci.video_profile, has("1080p") ? CHIAKI_VIDEO_RESOLUTION_PRESET_1080p : CHIAKI_VIDEO_RESOLUTION_PRESET_720p,
                                        has("60fps") ? CHIAKI_VIDEO_FPS_PRESET_60 : CHIAKI_VIDEO_FPS_PRESET_30);
    if(auto bp = opt.find("br="); bp != std::string::npos) ci.video_profile.bitrate = unsigned(std::stoul(opt.substr(bp + 3)));
    if(has("h265")) ci.video_profile.codec = CHIAKI_CODEC_H265;
    ci.enable_dualsense = has("ds");
    log.line("native opts=[%s] %ux%u@%u br=%u ds=%d", opt.c_str(), ci.video_profile.width, ci.video_profile.height, ci.video_profile.max_fps, ci.video_profile.bitrate, ci.enable_dualsense ? 1 : 0);
    ci.holepunch_session = link.session();
    std::memcpy(ci.psn_account_id, o.accountId.data(), sizeof ci.psn_account_id < o.accountId.size() ? sizeof ci.psn_account_id : o.accountId.size());
    ci.packet_loss_max = 0.05;
    auto sess = std::make_unique<ChiakiSession>();
    if(chiaki_session_init(sess.get(), &ci, vprChiakiLog()) != CHIAKI_ERR_SUCCESS) { log.line("error=native init"); return 2; }
    link.release();
    NativeCtx ctx; ctx.log = &log;
    chiaki_session_set_event_cb(sess.get(), nativeEvent, &ctx);
    if(chiaki_session_start(sess.get()) != CHIAKI_ERR_SUCCESS) { log.line("error=native start"); chiaki_session_fini(sess.get()); return 2; }
    log.line("native=started");
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    {
        std::unique_lock<std::mutex> l(ctx.mu);
        while(!ctx.quit && !stop.load() && std::chrono::steady_clock::now() < until) ctx.cv.wait_for(l, std::chrono::milliseconds(200));
    }
    log.line("native=end connected=%d quit=%d", ctx.connected ? 1 : 0, ctx.quit ? 1 : 0);
    chiaki_session_stop(sess.get());
    chiaki_session_join(sess.get());
    chiaki_session_fini(sess.get());
    return ctx.connected ? 0 : 2;
}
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
    if(o.autoWait && !o.dryRun) {
        // 대기: PS5 가 휴식 중인 것처럼 답하다가, Veyra 의 깨우기(WAKEUP) 또는 9295 접속이 오면 통로를 연다.
        // (Veyra 의 세션 요청은 5초만 기다리므로, 접속으로 깨운 첫 시도는 실패하고 다음 시도에 붙는다)
        std::string hid;
        { std::ifstream hf(o.logDir / "last_host_id.txt"); std::getline(hf, hid); }
        std::atomic<int> why{0};
        {
            std::unique_ptr<DiscoveryEmu> sd;
            std::thread tsd;
            if(hid.size() == 12) {
                DiscoveryInfo sdi; sdi.hostId = hid;
                sd = std::make_unique<DiscoveryEmu>(sdi, [] { return ConsoleState::Standby; }, [&why](std::uint64_t) { int z = 0; why.compare_exchange_strong(z, 1); }, o.bindIp, o.discoveryPort);
                if(!sd->ok()) sd.reset();
                else tsd = std::thread([&] { sd->pump(stop); });
            }
            vpr_sock ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            { int one = 1; setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one); }
            sockaddr_in la{}; la.sin_family = AF_INET; la.sin_port = htons(o.ctrlPort); inet_pton(AF_INET, o.bindIp.c_str(), &la.sin_addr);
            bool lok = ls != INVALID_SOCKET && bind(ls, reinterpret_cast<sockaddr*>(&la), sizeof la) == 0 && listen(ls, 4) == 0;
            log.line("serve=standby discovery=%d listen=%d host=%s", sd ? 1 : 0, lok ? 1 : 0, hid.empty() ? "-" : hid.c_str());
            if(!lok && !sd) { if(ls != INVALID_SOCKET) closesocket_compat(ls); return fail("standby bind"); }
            while(!stop.load() && why.load() == 0) {
                if(o.wakeNow && o.wakeNow->exchange(false)) { int z = 0; why.compare_exchange_strong(z, 3); break; }
                if(!lok) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); continue; }
                fd_set rd; FD_ZERO(&rd); FD_SET(ls, &rd); timeval tv{0, 100000};
                int mx = 0;
#ifndef _WIN32
                mx = int(ls) + 1;
#endif
                if(select(mx, &rd, nullptr, nullptr, &tv) > 0) {
                    vpr_sock c = accept(ls, nullptr, nullptr);
                    if(c != INVALID_SOCKET) closesocket_compat(c);
                    int z = 0; why.compare_exchange_strong(z, 2);
                }
            }
            if(ls != INVALID_SOCKET) closesocket_compat(ls);
            if(sd) {
                // 대기용 탐색 응답기를 멈춘다(stop 은 세션 전체 것이라 따로 끊을 수 없으니 소켓을 닫아 pump 를 빠져나오게 한다)
                sd->shutdown();
                if(tsd.joinable()) tsd.join();
            }
        }
        if(stop.load()) { log.line("serve=stopped"); return 0; }
        log.line("serve=wake by=%s", why.load() == 1 ? "veyra_wakeup" : why.load() == 3 ? "user" : "veyra_connect");
        if(o.endNow) o.endNow->store(false); // 대기 중에 눌린 세션 끊기는 버린다
    }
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
    if(!o.dryRun && std::filesystem::exists(o.logDir / "native_test")) {
        log.line("native=on (logs\\native_test 있음: chiaki 원본 흐름 진단)");
        return runNativeProbe(*link, o, log, stop);
    }
    // 2) 재등록
    std::unique_ptr<RegistBackend> rb = o.dryRun ? std::unique_ptr<RegistBackend>(new DryRegistBackend)
                                                 : makeChiakiRegistBackend(link->session(), link->rudp());
    RegistOptions ro; ro.accountId = o.accountId; ro.haveAccount = o.haveAccount; ro.timeoutMs = o.registTimeoutMs;
    auto rr = PsnRegist(*rb).registerOverRudp(ro);
    if(!rr.ok) return fail(rr.error);
    { std::ofstream hf(o.logDir / "last_host_id.txt", std::ios::trunc); hf << rr.keys.mac; }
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
        rt->setMorning(rr.keys.morning);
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
    // ── 진단: 로그 폴더에 loopback_test 가 있으면, 원본 chiaki 를 'LAN 클라이언트'로 127.0.0.1(이 중계)에 붙인다.
    //    Veyra 와 똑같은 길(중계의 세션 요청·ctrl 다시 암호화·데이터 중계)을 원본 클라이언트로 재현해, 실패가 중계 탓인지 Veyra 탓인지 가른다.
    NativeCtx loopCtx; loopCtx.log = &log;
    std::unique_ptr<ChiakiSession> loopSess;
    int loopDelaySec = 0;
    if(!o.dryRun && std::filesystem::exists(o.logDir / "loopback_test")) {
        std::ifstream lf(o.logDir / "loopback_test"); std::stringstream ls; ls << lf.rdbuf();
        std::string lo = ls.str(); auto dp = lo.find("delay=");
        if(dp != std::string::npos) loopDelaySec = std::atoi(lo.c_str() + dp + 6);
    }
    auto loopStartAt = std::chrono::steady_clock::now() + std::chrono::seconds(loopDelaySec);
    bool loopPending = !o.dryRun && std::filesystem::exists(o.logDir / "loopback_test");
    if(loopPending) log.line("loopback=scheduled delay_s=%d", loopDelaySec);
    auto startLoopback = [&]() {
        ChiakiConnectInfo lci; std::memset(&lci, 0, sizeof lci);
        lci.ps5 = true; lci.host = "127.0.0.1";
        chiaki_connect_video_profile_preset(&lci.video_profile, CHIAKI_VIDEO_RESOLUTION_PRESET_1080p, CHIAKI_VIDEO_FPS_PRESET_60);
        lci.video_profile.bitrate = 15000;
        lci.enable_dualsense = true;
        std::memcpy(lci.regist_key, rr.keys.registKey.data(), 16);
        std::memcpy(lci.morning, rr.keys.morning.data(), 16);
        lci.packet_loss_max = 0.05;
        loopSess = std::make_unique<ChiakiSession>();
        if(chiaki_session_init(loopSess.get(), &lci, vprChiakiLog()) != CHIAKI_ERR_SUCCESS) { log.line("loopback=init_fail"); loopSess.reset(); }
        else {
            chiaki_session_set_event_cb(loopSess.get(), nativeEvent, &loopCtx);
            if(chiaki_session_start(loopSess.get()) != CHIAKI_ERR_SUCCESS) { log.line("loopback=start_fail"); chiaki_session_fini(loopSess.get()); loopSess.reset(); }
            else log.line("loopback=started (원본 chiaki LAN 클라이언트 → 127.0.0.1 중계)");
        }
    };


    // 6) 데이터 중계: ctrl 이 열린 뒤 DATA 구멍을 뚫고 붙인다
    std::unique_ptr<DataBridge> data; std::thread tData;
    vpr_sock dryRemote = INVALID_SOCKET;
    std::atomic<bool> streamSeen{false};
    std::uint64_t downAtStream = 0; bool runningLogged = false, stallLogged = false;
    auto readyAt = std::chrono::steady_clock::now(), lastClientAt = readyAt; bool sawCtrl = false;
    auto streamAt = std::chrono::steady_clock::now();
    auto lastStats = std::chrono::steady_clock::now();
    int rc = 0;
    while(!stop.load()) {
        if(loopPending && std::chrono::steady_clock::now() >= loopStartAt) { loopPending = false; startLoopback(); }
        if(o.runMs > 0 && std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(o.runMs)) break;
        if(o.endNow && o.endNow->exchange(false)) { log.line("serve=user_end"); break; }
        if(o.autoWait && !o.dryRun) {
            auto nowA = std::chrono::steady_clock::now();
            if(ctrl.stats().ctrlReqs.load() > 0) {
                if(!sawCtrl) { sawCtrl = true; lastClientAt = nowA; }
                if(ctrl.clientActive()) lastClientAt = nowA;
                else if(nowA - lastClientAt > std::chrono::seconds(3)) { log.line("serve=veyra_gone"); break; }
            } else if(nowA - readyAt > std::chrono::seconds(120)) { log.line("serve=no_client"); break; }
        }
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
            if(!o.dryRun) {
                data->enableSwitchGate();
                auto* rtg = static_cast<RudpCtrlTransport*>(tr.get());
                DataBridge* dg = data.get();
                rtg->setSwitchAckHook([dg] { dg->releaseStream(); });
            }
            data->setStreamStartHook([&] { log.line("data switch-to-stream"); ctrl.notifyStreamStart(); streamSeen = true; });
            data->setTraceHook([&log](const char* l) { log.line("%s", l); }, std::filesystem::exists(o.logDir / "trace_packets") ? 200 : 60);
            if(std::filesystem::exists(o.logDir / "trace_packets")) {
                auto* rtp = o.dryRun ? nullptr : static_cast<RudpCtrlTransport*>(tr.get());
                auto lsDone = std::make_shared<int>(0), downHex = std::make_shared<int>(0), upHex = std::make_shared<int>(0);
                data->setPacketHook([&log, rtp, lsDone, downHex, upHex](int dir, const char* b, int n) {
                    auto hex = [](const char* d, int k) { std::string r; char t[4]; for(int i = 0; i < k; ++i) { std::snprintf(t, sizeof t, "%02x", unsigned(static_cast<unsigned char>(d[i]))); r += t; } return r; };
                    if(dir == 0) {
                        if(rtp && *lsDone < 3 && n > 200) {
                            std::string js = rtp->decodeLaunchSpec(reinterpret_cast<const std::uint8_t*>(b), std::size_t(n));
                            if(!js.empty()) { ++*lsDone; for(std::size_t o2 = 0; o2 < js.size(); o2 += 700) log.line("vpr: launchspec len=%zu at=%zu %s", js.size(), o2, js.substr(o2, 700).c_str()); }
                        }
                        if(n > 200 && *upHex < 100) { *upHex += 50; std::string hx = hex(b, n); for(std::size_t o3 = 0; o3 < hx.size(); o3 += 900) log.line("vpr: hex bigup n=%d at=%zu %s", n, o3, hx.substr(o3, 900).c_str()); }
                        if(*upHex % 50 < 6 && n <= 200) { ++*upHex; log.line("vpr: hex up n=%d %s", n, hex(b, n).c_str()); }
                    } else if(*downHex < 8 && n <= 400) { ++*downHex; log.line("vpr: hex down n=%d %s", n, hex(b, n).c_str()); }
                });
            }
            tData = std::thread([&] { data->pump(stop); });
            log.line("data=open");
        }
        if(data && streamSeen && !runningLogged) {
            if(downAtStream == 0) { downAtStream = data->stats().down + 1; streamAt = std::chrono::steady_clock::now(); }
            else if(data->stats().down >= downAtStream + 200) { log.line("stream=running"); runningLogged = true; }
            else if(!stallLogged && std::chrono::steady_clock::now() - streamAt > std::chrono::seconds(15)) {
                log.line("stream=stalled down=%llu", (unsigned long long)(data->stats().down - downAtStream + 1)); stallLogged = true;
            }
        }
        if(data && std::chrono::steady_clock::now() - lastStats >= std::chrono::seconds(10)) {
            lastStats = std::chrono::steady_clock::now();
            log.line("stats up=%llu down=%llu dropped=%llu",
                     (unsigned long long)data->stats().up, (unsigned long long)data->stats().down, (unsigned long long)data->stats().dropped);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if(loopSess) { log.line("loopback=end connected=%d quit=%d", loopCtx.connected ? 1 : 0, loopCtx.quit ? 1 : 0); chiaki_session_stop(loopSess.get()); chiaki_session_join(loopSess.get()); chiaki_session_fini(loopSess.get()); loopSess.reset(); }
    if(!o.dryRun && tr) static_cast<RudpCtrlTransport*>(tr.get())->setSwitchAckHook({});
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
