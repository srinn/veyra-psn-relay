// 단위 시험 실행기: vpr_tests <이름> [--dir 경로]
#include "ProfileWriter.h"
#include "DataBridge.h"
#include "CtrlBridge.h"
#include "PsnRegist.h"
#include "DiscoveryEmu.h"
#include "RudpCtrlTransport.h"
#include "Serve.h"
#include "TokenStore.h"
#include <functional>
#include "ServeStatus.h"
#include "RelayController.h"
#include "LoginFlow.h"
#include "AppSettings.h"
#include "Http.h"
#include <chiaki/log.h>
#include <chiaki/remote/rudp.h>
#include <chiaki/rpcrypt.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>
#include <atomic>
#include <thread>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace vpr;
namespace fs = std::filesystem;
namespace {
VeyraProfile sample() {
    VeyraProfile p; p.host = "127.0.0.1"; p.consoleId = "5c843c3eec75";
    for(int i = 0; i < 8; ++i) p.accountId[i] = std::uint8_t(0x10 + i);
    for(int i = 0; i < 16; ++i) { p.registrationKey[i] = std::uint8_t(0xA0 + i); p.sessionKey[i] = std::uint8_t(0x50 + i); }
    return p;
}
std::string arg(int argc, char** argv, const char* k, const std::string& d) {
    for(int i = 2; i + 1 < argc; ++i) if(std::string(argv[i]) == k) return argv[i + 1];
    return d;
}

// ---- 데이터 중계 시험: 가짜 PS5 와 가짜 Veyra 를 루프백에 띄운다 ----
struct Udp {
    vpr_sock s = INVALID_SOCKET; sockaddr_in addr{};
    explicit Udp(std::uint16_t port = 0) {
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        addr.sin_family = AF_INET; addr.sin_port = htons(port); inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        int l = sizeof addr; getsockname(s, reinterpret_cast<sockaddr*>(&addr), &l);
        DWORD to = 1000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof to);
    }
    ~Udp() { closesocket(s); }
    void send(const std::string& d, const sockaddr_in& to) { sendto(s, d.data(), int(d.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to); }
    std::string recv(sockaddr_in* from = nullptr) { char b[4096]; sockaddr_in f{}; int l = sizeof f; int n = recvfrom(s, b, sizeof b, 0, reinterpret_cast<sockaddr*>(&f), &l); if(from) *from = f; return n > 0 ? std::string(b, n) : std::string(); }
};
sockaddr_in loop(std::uint16_t port) { sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr); return a; }
int dataBridgeCase(const std::string& c, bool expectForward) {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    Udp ps5, bridgeRemote;                 // 가짜 PS5, 중계기의 홀펀칭 소켓 대역
    DataBridge br(bridgeRemote.s, ps5.addr, "127.0.0.1", 19296, 19297);
    if(!br.ok()) { std::puts("error=bind"); return 2; }
    std::atomic<bool> stop{false};
    std::thread th([&] { br.pump(stop); });
    int rc = 2;
    if(c == "data_bridge_phases" || c == "data_bridge_mtu") {
        std::string payload = c == "data_bridge_mtu" ? std::string(1454, '\x5a') : std::string("senkusha");
        Udp veyraSenk, veyraStream;
        veyraSenk.send(payload, loop(19297));
        sockaddr_in from{}; auto got = ps5.recv(&from);
        ps5.send("reply-" + got.substr(0, 4), from);
        auto back1 = veyraSenk.recv();
        veyraStream.send("stream", loop(19296));
        auto got2 = ps5.recv(&from);
        ps5.send("reply-strm", from);
        auto back2 = veyraStream.recv();
        bool ok = got == payload && back1 == "reply-" + payload.substr(0, 4) && got2 == "stream" && back2 == "reply-strm";
        double p50, p99; percentilesUs(br.stats().forwardNs, p50, p99);
        std::printf("data=%s up=%llu down=%llu forward_p50_us=%.1f forward_p99_us=%.1f\n", ok ? "ok" : "bad",
                    (unsigned long long)br.stats().up, (unsigned long long)br.stats().down, p50, p99);
        rc = ok ? 0 : 2;
    } else if(c == "data_bridge_foreign_source") {
        Udp veyra, stranger;
        veyra.send("hello", loop(19296)); sockaddr_in from{}; ps5.recv(&from);
        stranger.send("inject", bridgeRemote.addr);   // PS5 가 아닌 곳에서 온 패킷
        auto leaked = veyra.recv();
        bool dropped = leaked.empty();
        std::printf("foreign=%s\n", dropped ? "dropped" : "forwarded");
        rc = expectForward ? (dropped ? 2 : 0) : (dropped ? 0 : 2);
    }
    stop = true; th.join();
    return rc;
}

// ---- ctrl 중계 시험: 가짜 RUDP(가짜 PS5)와 가짜 Veyra(TCP)를 루프백에 띄운다 ----
struct FakeRudp : CtrlTransport {
    std::mutex mu; std::condition_variable cv;
    std::vector<std::pair<CtrlKind, std::string>> sent;
    std::deque<std::string> toVeyra;
    bool send(CtrlKind k, const std::uint8_t* d, std::size_t n) override {
        std::lock_guard<std::mutex> l(mu);
        sent.emplace_back(k, n ? std::string(reinterpret_cast<const char*>(d), n) : std::string());
        cv.notify_all(); return true;
    }
    int recv(std::uint8_t* b, std::size_t cap, int ms) override {
        std::unique_lock<std::mutex> l(mu);
        if(!cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return !toVeyra.empty(); })) return 0;
        auto m = std::move(toVeyra.front()); toVeyra.pop_front();
        std::size_t n = (std::min)(cap, m.size()); std::memcpy(b, m.data(), n); return int(n);
    }
    void reply(const std::string& m) { std::lock_guard<std::mutex> l(mu); toVeyra.push_back(m); cv.notify_all(); }
    bool waitSent(std::size_t count, int ms = 2000) {
        std::unique_lock<std::mutex> l(mu);
        return cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return sent.size() >= count; });
    }
    std::size_t count() { std::lock_guard<std::mutex> l(mu); return sent.size(); }
    bool at(std::size_t i, CtrlKind k, const std::string& d) { std::lock_guard<std::mutex> l(mu); return i < sent.size() && sent[i].first == k && sent[i].second == d; }
};
struct Tcp {
    vpr_sock s = INVALID_SOCKET;
    bool connectTo(std::uint16_t port) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
        DWORD to = 2000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof to);
        sockaddr_in a = loop(port);
        return connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
    }
    ~Tcp() { if(s != INVALID_SOCKET) closesocket(s); }
    void close() { closesocket(s); s = INVALID_SOCKET; }
    void send(const std::string& d) { ::send(s, d.data(), int(d.size()), 0); }
    std::string recvExact(std::size_t n) {
        std::string out; char b[4096];
        while(out.size() < n) { int k = recv(s, b, int((std::min)(sizeof b, n - out.size())), 0); if(k <= 0) break; out.append(b, std::size_t(k)); }
        return out;
    }
    // 1: 상대가 끊었다, 0: 아직 열려 있다(시간 초과), 2: 데이터가 왔다
    int closedState() {
        char b[64]; int k = recv(s, b, sizeof b, 0);
        if(k > 0) return 2;
        if(k == 0) return 1;
        return WSAGetLastError() == WSAETIMEDOUT ? 0 : 1;
    }
};
std::string ctrlMsg(std::uint16_t type, const std::string& payload) {
    std::string m(8, '\0');
    std::uint32_t n = std::uint32_t(payload.size());
    m[0] = char(n >> 24); m[1] = char(n >> 16); m[2] = char(n >> 8); m[3] = char(n);
    m[4] = char(type >> 8); m[5] = char(type);
    return m + payload;
}
void pause(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
int ctrlBridgeCase(const std::string& c, bool expectAccept) {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    FakeRudp f;
    CtrlBridge br(f, "127.0.0.1", 19295);
    if(!br.ok()) { std::puts("error=bind"); return 2; }
    std::atomic<bool> stop{false};
    std::thread th([&] { br.pump(stop); });
    const std::string init = "GET /sie/ps5/rp/sess/init HTTP/1.1\r\nHost: 127.0.0.1:9295\r\nUser-Agent: remoteplay Windows\r\nRP-Registkey: 3031323334353637\r\nRp-Version: 1.0\r\n\r\n";
    const std::string ctrlReq = "GET /sie/ps5/rp/sess/ctrl HTTP/1.1\r\nHost: 127.0.0.1:9295\r\nRP-Auth: QUJDRA==\r\nRP-Did: RElE\r\nRP-ControllerType: 3\r\nRP-ClientType: 11\r\nRP-OSType: Win10.0.0\r\nRP-ConPath: 1\r\nRP-StartBitrate: AAAA\r\nRP-StreamingType: AQAAAA==\r\nRp-Version: 1.0\r\n\r\n";
    int rc = 2;
    if(c == "ctrl_bridge_roundtrip") {
        bool ok = true; const char* why = "";
        { // 세션 요청: 그대로 보내고 응답을 그대로 돌려준다
            Tcp a; ok = a.connectTo(19295); a.send(init);
            if(!(f.waitSent(1) && f.at(0, CtrlKind::SessionHttp, init))) { ok = false; why = "init_up"; }
            const std::string resp = "HTTP/1.1 200 OK\r\nRP-Nonce: AAECAwQFBgcICQoLDA0ODw==\r\nContent-Length: 0\r\n\r\n";
            f.reply(resp);
            if(ok && a.recvExact(resp.size()) != resp) { ok = false; why = "init_down"; }
        }
        Tcp b;
        if(ok) {
            b.connectTo(19295); b.send(ctrlReq);
            if(!(f.waitSent(2) && f.at(1, CtrlKind::CtrlHttp, ctrlReq))) { ok = false; why = "ctrl_req"; }
            const std::string resp = "HTTP/1.1 200 OK\r\nRP-Server-Type: AQAAAA==\r\nContent-Length: 0\r\n\r\n";
            f.reply(resp);
            if(ok && b.recvExact(resp.size()) != resp) { ok = false; why = "ctrl_resp"; }
        }
        if(ok) { // 한 번에 쓴 ctrl 메시지 두 개는 RUDP 메시지 두 개가 된다
            auto m1 = ctrlMsg(0x01fe, "heartbeat"), m2 = ctrlMsg(0x0030, std::string(300, '\x11'));
            b.send(m1 + m2);
            if(!(f.waitSent(4) && f.at(2, CtrlKind::CtrlMsg, m1) && f.at(3, CtrlKind::CtrlMsg, m2))) { ok = false; why = "ctrl_msgs"; }
            auto back = ctrlMsg(0x0031, "pong");
            f.reply(back);
            if(ok && b.recvExact(back.size()) != back) { ok = false; why = "ctrl_down"; }
        }
        if(ok) { // switch-to-stream 은 세션에 한 번만
            br.notifyStreamStart(); br.notifyStreamStart();
            if(!(f.count() == 5 && f.at(4, CtrlKind::SwitchToStream, ""))) { ok = false; why = "switch"; }
        }
        std::printf("ctrl=%s%s%s msgs=%zu\n", ok ? "ok" : "bad", ok ? "" : " at=", why, f.count());
        rc = ok ? 0 : 2;
    } else if(c == "ctrl_bridge_fragmented") {
        bool ok = true; const char* why = "";
        Tcp b; b.connectTo(19295);
        b.send(ctrlReq.substr(0, 3)); pause(30);
        b.send(ctrlReq.substr(3, 40)); pause(30);
        if(f.count() != 0) { ok = false; why = "early_head"; }
        b.send(ctrlReq.substr(43)); 
        if(ok && !(f.waitSent(1) && f.at(0, CtrlKind::CtrlHttp, ctrlReq))) { ok = false; why = "head"; }
        auto m = ctrlMsg(0x0030, std::string(200, '\x22'));
        b.send(m.substr(0, 3)); pause(30);
        b.send(m.substr(3, 10)); pause(30);
        if(ok && f.count() != 1) { ok = false; why = "early_msg"; }
        b.send(m.substr(13));
        if(ok && !(f.waitSent(2) && f.at(1, CtrlKind::CtrlMsg, m) && f.count() == 2)) { ok = false; why = "msg"; }
        std::printf("ctrl=%s%s%s msgs=%zu\n", ok ? "ok" : "bad", ok ? "" : " at=", why, f.count());
        rc = ok ? 0 : 2;
    } else if(c == "ctrl_bridge_garbage") {
        Tcp g; g.connectTo(19295);
        const char tls[] = {0x16, 0x03, 0x01, 0x00, 0x2f, 'g', 'a', 'r', 'b', 'a', 'g', 'e'};
        g.send(std::string(tls, sizeof tls));
        bool closed = g.closedState() == 1;
        bool accepted = !closed || f.count() != 0;
        std::printf("garbage=%s forwarded=%zu rejected=%llu\n", accepted ? "accepted" : "closed", f.count(), (unsigned long long)br.stats().rejected.load());
        rc = expectAccept ? (accepted ? 0 : 2) : (accepted ? 2 : 0);
    }
    stop = true; th.join();
    return rc;
}

// ---- PSN 재등록 시험: 가짜 PS5 가 delayMs 뒤에 등록 응답을 준다 ----
struct FakeRegist : RegistBackend {
    int delayMs = 10; bool succeed = true;
    std::array<std::uint8_t, 8> gotAccount{};
    std::thread th;
    std::atomic<bool> stopped{false};
    bool start(const std::array<std::uint8_t, 8>& acc, RegistDone done) override {
        gotAccount = acc;
        th = std::thread([this, done] {
            auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
            while(std::chrono::steady_clock::now() < until) { if(stopped) { done(RegistOutcome::Canceled, nullptr); return; } pause(5); }
            RegistHostData d;
            std::memcpy(d.rpRegistKey, "3f2a9c1b", 8);
            for(int i = 0; i < 16; ++i) d.rpKey[i] = std::uint8_t(0xa0 + i);
            d.rpKeyType = 2;
            const std::uint8_t mac[6] = {0x5c, 0x84, 0x3c, 0x3e, 0xec, 0x75}; std::memcpy(d.serverMac, mac, 6);
            std::memcpy(d.nickname, "PS5-123", 7);
            done(succeed ? RegistOutcome::Success : RegistOutcome::Failed, succeed ? &d : nullptr);
        });
        return true;
    }
    void stop() override { stopped = true; }
    ~FakeRegist() override { stopped = true; if(th.joinable()) th.join(); }
};
int registCase(const std::string& c) {
    FakeRegist f;
    RegistOptions o; o.haveAccount = parseAccountId("1234567890123456789", o.accountId);
    if(c == "regist_rudp_slow") { f.delayMs = 1500; o.timeoutMs = 3000; }
    else if(c == "regist_rudp_timeout") { f.delayMs = 2000; o.timeoutMs = 300; }
    else if(c == "regist_rudp_failed") { f.succeed = false; }
    else { o.timeoutMs = 3000; }
    PsnRegist p(f);
    auto r = p.registerOverRudp(o);
    if(!r.ok) { std::printf("error=%s elapsed_ms=%lld\n", r.error.c_str(), r.elapsedMs); return 2; }
    std::array<std::uint8_t, 16> wantKey{}; std::memcpy(wantKey.data(), "3f2a9c1b", 8);
    bool morningOk = true; for(int i = 0; i < 16; ++i) morningOk = morningOk && r.keys.morning[i] == std::uint8_t(0xa0 + i);
    // 1234567890123456789 = 0x112210F47DE98115 → 리틀엔디언
    const std::uint8_t wantAcc[8] = {0x15, 0x81, 0xe9, 0x7d, 0xf4, 0x10, 0x22, 0x11};
    bool accOk = std::memcmp(f.gotAccount.data(), wantAcc, 8) == 0;
    bool ok = r.keys.registKey == wantKey && morningOk && r.keys.keyType == 2 && r.keys.mac == "5c843c3eec75" && r.keys.nickname == "PS5-123" && accOk;
    bool slowOk = c != "regist_rudp_slow" || r.elapsedMs >= 1400;
    std::printf("keys=%s account=%s elapsed_ms=%lld\n", ok && slowOk ? "ok" : "bad", accOk ? "ok" : "bad", r.elapsedMs);
    return ok && slowOk ? 0 : 2;
}

// ---- 탐색·깨우기 시험: 가짜 Veyra 가 127.0.0.1:19302 로 chiaki 형식 패킷을 보낸다 ----
int discoveryCase(const std::string& c, bool expectReply) {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    std::mutex mu; std::condition_variable cv; bool woke = false; std::uint64_t cred = 0;
    DiscoveryInfo info; info.hostId = "5c843c3eec75"; info.hostName = "PS5-123";
    bool standby = c == "discovery_standby";
    DiscoveryEmu emu(info, [&] { return standby ? ConsoleState::Standby : ConsoleState::Ready; },
                     [&](std::uint64_t v) { std::lock_guard<std::mutex> l(mu); woke = true; cred = v; cv.notify_all(); },
                     "127.0.0.1", 19302);
    if(!emu.ok()) { std::puts("error=bind"); return 2; }
    std::atomic<bool> stop{false};
    std::thread th([&] { emu.pump(stop); });
    Udp veyra;
    int rc = 2;
    if(c == "discovery_srch" || c == "discovery_standby") {
        veyra.send("SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n", loop(19302));
        auto r = veyra.recv();
        std::printf("%s", r.c_str());
        std::string head = standby ? "HTTP/1.1 620 Server Standby\n" : "HTTP/1.1 200 Ok\n";
        bool ok = r.rfind(head, 0) == 0 && r.find("host-id:5C843C3EEC75\n") != std::string::npos && r.find("host-type:PS5\n") != std::string::npos
                  && r.find("host-request-port:997\n") != std::string::npos && r.find("device-discovery-protocol-version:00030010\n") != std::string::npos;
        std::printf("srch=%s\n", ok ? "ok" : "bad");
        rc = ok ? 0 : 2;
    } else if(c == "discovery_wakeup") {
        veyra.send("WAKEUP * HTTP/1.1\nclient-type:vr\nauth-type:R\nmodel:w\napp-type:r\nuser-credential:3405691582\ndevice-discovery-protocol-version:00030010\n", loop(19302));
        bool got;
        { std::unique_lock<std::mutex> l(mu); got = cv.wait_for(l, std::chrono::seconds(2), [&] { return woke; }); }
        bool ok = got && cred == 3405691582ull;
        std::printf("wake=%s credential_ok=%d\n", ok ? "psn" : "none", ok ? 1 : 0);
        rc = ok ? 0 : 2;
    } else { // discovery_malformed · discovery_ps4
        if(c == "discovery_ps4") veyra.send("SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00020020\n", loop(19302));
        else {
            veyra.send("SRCH garbage\n\x01\x02", loop(19302));
            veyra.send(std::string("\x00\xff\x10SRCH * HTTP/1.1\n", 19), loop(19302));
            veyra.send("WAKEUP * HTTP/1.1\nuser-credential:12ab\ndevice-discovery-protocol-version:00030010\n", loop(19302));
        }
        auto r = veyra.recv();  // 1초 안에 아무것도 안 와야 한다
        bool replied = !r.empty() || woke;
        std::printf("malformed=%s ignored=%llu\n", replied ? "replied" : "ignored", (unsigned long long)emu.stats().ignored.load());
        rc = expectReply ? (replied ? 0 : 2) : (replied ? 2 : 0);
    }
    stop = true; th.join();
    return rc;
}

// ---- RUDP ctrl 통로 시험: 가짜 PS5(UDP)가 받은 RUDP 머리를 본다 ----
int rudpTransportCase(const std::string& c, bool expectSend) {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    if(c == "rudp_transport_null") {
        RudpCtrlTransport t(nullptr);
        std::string m = ctrlMsg(0x01fe, "hb");
        bool sent = t.send(CtrlKind::CtrlMsg, reinterpret_cast<const std::uint8_t*>(m.data()), m.size())
                 || t.send(CtrlKind::SwitchToStream, nullptr, 0);
        std::printf("send=%s\n", sent ? "accepted" : "rejected");
        return expectSend ? (sent ? 0 : 2) : (sent ? 2 : 0);
    }
    Udp ps5;
    chiaki_socket_t cs = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if(connect(cs, reinterpret_cast<sockaddr*>(&ps5.addr), sizeof ps5.addr) != 0) { std::puts("error=connect"); return 2; }
    static ChiakiLog log; chiaki_log_init(&log, CHIAKI_LOG_ERROR, chiaki_log_cb_print, nullptr);
    rudp_t* r = chiaki_rudp_init(&cs, &log);
    if(!r) { std::puts("error=rudp init"); return 2; }
    bool ok = true; const char* why = "";
    {
        RudpCtrlTransport t(r);
        auto check = [&](std::size_t payload) {
            std::string m = ctrlMsg(0x0030, std::string(payload - 8, '\x33'));
            if(!t.send(CtrlKind::CtrlMsg, reinterpret_cast<const std::uint8_t*>(m.data()), m.size())) return false;
            auto p = ps5.recv();
            if(p.size() != 10 + m.size()) return false;
            const auto* u = reinterpret_cast<const unsigned char*>(p.data());
            std::uint32_t k = (std::uint32_t(u[2]) << 24) | (std::uint32_t(u[3]) << 16) | (std::uint32_t(u[4]) << 8) | u[5];
            std::uint16_t type = std::uint16_t((u[6] << 8) | u[7]);
            return k == 0x244F244Fu && type == 0x0230 && p.substr(10) == m;
        };
        if(c == "rudp_transport_ctrl") {
            if(!check(40)) { ok = false; why = "ctrl"; }
            if(ok && !t.send(CtrlKind::SwitchToStream, nullptr, 0)) { ok = false; why = "switch_send"; }
            if(ok && ps5.recv().empty()) { ok = false; why = "switch_recv"; }
        } else { // rudp_transport_large: 상한 꼭 맞는 메시지는 가고, 한 바이트 넘으면 거부
            if(!check(RudpCtrlTransport::kMaxCtrlMessage)) { ok = false; why = "max"; }
            std::string over(RudpCtrlTransport::kMaxCtrlMessage + 1, '\x44');
            if(ok && t.send(CtrlKind::CtrlMsg, reinterpret_cast<const std::uint8_t*>(over.data()), over.size())) { ok = false; why = "over_accepted"; }
        }
    }
    chiaki_rudp_fini(r);
    closesocket(cs);
    std::printf("rudp=%s%s%s\n", ok ? "ok" : "bad", ok ? "" : " at=", why);
    return ok ? 0 : 2;
}

int servePortBusyCase() {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    Udp squatter(19296);                    // 스트림 포트를 먼저 차지한다
    ServeOptions o; o.dryRun = true; o.accessToken = "fixture-access";
    o.haveAccount = parseAccountId("1234567890123456789", o.accountId);
    o.logDir = fs::temp_directory_path() / "vpr_serve_busy";
    std::error_code ec; fs::remove_all(o.logDir, ec);
    o.ctrlPort = 19295; o.streamPort = 19296; o.senkushaPort = 19297; o.discoveryPort = 19302; o.runMs = 300;
    std::atomic<bool> stop{false};
    int rc = runServe(o, stop);
    std::ifstream f(o.logDir / "vpr.log"); std::string logText((std::istreambuf_iterator<char>(f)), {});
    bool reported = rc != 0 && logText.find("error=port busy stream 19296") != std::string::npos && logText.find("serve=ready") == std::string::npos;
    std::printf("busy=%s rc=%d\n", reported ? "reported" : "missed", rc);
    return reported ? 0 : 2;
}

int tokensCase(const std::string& c, bool expectLoad) {
    fs::path dir = fs::temp_directory_path() / "vpr_tokens_test";
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    TokenStore ts(dir / "tokens.dat");
    PsnTokens t; t.access = "ACCESS-abcdef0123456789"; t.refresh = c == "tokens_empty_refresh" ? "" : "REFRESH-9876543210fedcba"; t.expiresAt = 1764680000;
    if(c == "tokens_corrupt") {
        { std::ofstream f(ts.path(), std::ios::binary); f << "not a dpapi blob at all"; }
        std::string err; auto r = ts.load(&err);
        bool loaded = r.has_value();
        std::printf("corrupt=%s error=%s\n", loaded ? "loaded" : "rejected", err.c_str());
        return expectLoad ? (loaded ? 0 : 2) : (loaded ? 2 : 0);
    }
    auto w = ts.save(t);
    if(!w.ok) { std::printf("error=%s\n", w.error.c_str()); return 2; }
    if(c == "tokens_encrypted") {
        std::ifstream f(ts.path(), std::ios::binary); std::string raw((std::istreambuf_iterator<char>(f)), {});
        bool leaked = raw.find("ACCESS-abcdef") != std::string::npos || raw.find("REFRESH-9876") != std::string::npos;
        std::printf("plaintext=%s bytes=%zu\n", leaked ? "present" : "absent", raw.size());
        return leaked ? 2 : 0;
    }
    std::string err; auto r = ts.load(&err);
    bool ok = r && r->access == t.access && r->refresh == t.refresh && r->expiresAt == t.expiresAt;
    std::printf("tokens=%s%s%s\n", ok ? "ok" : "bad", r ? "" : " error=", r ? "" : err.c_str());
    return ok ? 0 : 2;
}

// ---- 창 앱 부품 시험 ----
int uiStatusCase(const std::string& c, bool expectRunning) {
    ServeStatus st;
    if(c == "ui_status_flow") {
        const char* lines[] = {"serve=start dry_run=0 token_len=10", "link=open", "regist=ok key_type=2", "profile=x.dat", "serve=ready ctrl=9295",
                               "data=open", "stream=running", "serve=stopped"};
        RelayState want[] = {RelayState::Connecting, RelayState::Registering, RelayState::Registering, RelayState::Registering, RelayState::Ready,
                             RelayState::Ready, RelayState::Streaming, RelayState::Off};
        bool ok = st.view().state == RelayState::Off;
        for(int i = 0; i < 8; ++i) { st.feed(lines[i]); if(st.view().state != want[i]) { ok = false; std::printf("at=%d got=%s\n", i, relayStateName(st.view().state)); } }
        std::printf("status=%s\n", ok ? "ok" : "bad");
        return ok ? 0 : 2;
    }
    if(c == "ui_status_error") {
        st.feed("serve=start"); st.feed("link=failed stage=punch"); st.feed("error=timeout"); st.feed("serve=stopped");
        bool err = st.view().state == RelayState::Error && st.view().detail.find("홀펀칭") != std::string::npos;
        StatusView first = st.view();
        ServeStatus s2; s2.feed("serve=start"); s2.feed("error=no access token"); s2.feed("serve=stopped");
        bool tokenHint = s2.view().state == RelayState::Error && s2.view().detail.find("PSN 로그인") != std::string::npos;
        bool running = st.view().state == RelayState::Streaming || s2.view().state == RelayState::Streaming;
        { ServeStatus s3; s3.feed("data=open"); s3.feed("stream=stalled down=3");
          if(s3.view().state != RelayState::Error) { std::printf("stalled not error\n"); return 1; }
          s3.feed("stream=running"); if(s3.view().state != RelayState::Streaming) { std::printf("running after stalled failed\n"); return 1; } }
        std::printf("status=%s state=%s\n", err && tokenHint ? "error" : "bad", relayStateName(first.state));
        if(expectRunning) return running ? 0 : 2;
        return err && tokenHint ? 0 : 2;
    }
    if(c == "ui_status_steps") {
        st.feed("serve=start");
        bool ok = true;
        const char* steps[] = {"link=step upnp", "link=step create", "link=step start", "link=step punch"};
        const char* words[] = {"UPnP", "세션", "요청", "홀펀칭"};
        for(int i = 0; i < 4; ++i) { st.feed(steps[i]); if(st.view().state != RelayState::Connecting || st.view().detail.find(words[i]) == std::string::npos) ok = false; }
        st.feed("link=open");
        ok = ok && st.view().state == RelayState::Registering;
        std::printf("status=%s\n", ok ? "ok" : "bad");
        return ok ? 0 : 2;
    }
    // ui_status_noise
    st.feed("serve=start"); st.feed("link=open"); st.feed("serve=ready ctrl=9295");
    bool ok = true;
    const char* noise[] = {"", "   ", "stats up=10 down=12 dropped=0", "profile=y.dat", "garbage line", "console=PS5-123", "\r\n"};
    for(auto n : noise) if(st.feed(n) || st.view().state != RelayState::Ready) ok = false;
    std::printf("status=%s\n", ok ? "ok" : "bad");
    return ok ? 0 : 2;
}
bool waitFor(const std::function<bool()>& f, int ms) {
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while(std::chrono::steady_clock::now() < until) { if(f()) return true; pause(20); }
    return f();
}
ServeOptions uiDryOptions(int base) {
    ServeOptions o; o.dryRun = true; o.accessToken = "fixture-access";
    o.haveAccount = parseAccountId("1234567890123456789", o.accountId);
    o.logDir = fs::temp_directory_path() / "vpr_ui_relay";
    o.ctrlPort = std::uint16_t(base); o.streamPort = std::uint16_t(base + 1); o.senkushaPort = std::uint16_t(base + 2); o.discoveryPort = std::uint16_t(base + 7);
    return o;
}
int uiRelayCase(const std::string& c, bool expectReady) {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    std::atomic<int> lines{0};
    RelayController rc([&](const std::string&, const StatusView&) { ++lines; });
    if(c == "ui_relay_notoken") {
        auto o = uiDryOptions(29495); o.accessToken.clear();
        rc.start(o);
        waitFor([&] { return !rc.running(); }, 3000);
        auto v = rc.view();
        bool ready = v.state == RelayState::Ready;
        std::printf("relay=%s state=%s\n", v.state == RelayState::Error ? "error" : "bad", relayStateName(v.state));
        if(expectReady) return ready ? 0 : 2;
        return v.state == RelayState::Error ? 0 : 2;
    }
    if(c == "ui_relay_async_stop") {
        rc.start(uiDryOptions(29595));
        bool reached = waitFor([&] { return rc.view().state == RelayState::Ready; }, 3000);
        auto t0 = std::chrono::steady_clock::now();
        rc.requestStop();
        auto callMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        bool ended = waitFor([&] { return !rc.running(); }, 3000);
        bool ok = reached && callMs < 50 && ended && rc.view().state == RelayState::Off;
        std::printf("relay=%s call_ms=%lld ended=%d\n", ok ? "ok" : "bad", (long long)callMs, ended);
        return ok ? 0 : 2;
    }
    bool ok = rc.start(uiDryOptions(29395));
    if(c == "ui_relay_double" && rc.start(uiDryOptions(29395))) ok = false; // 두 번째는 거부
    bool reached = waitFor([&] { return rc.view().state == RelayState::Ready; }, 3000);
    rc.stop();
    bool off = rc.view().state == RelayState::Off && !rc.running();
    // 멈춘 뒤 다시 켤 수 있어야 한다
    bool again = rc.start(uiDryOptions(29395)) && waitFor([&] { return rc.view().state == RelayState::Ready; }, 3000);
    rc.stop();
    ok = ok && reached && off && again && lines.load() > 0;
    std::printf("relay=%s reached=%d off=%d again=%d lines=%d\n", ok ? "ok" : "bad", reached, off, again, lines.load());
    return ok ? 0 : 2;
}
int uiLoginCase(const std::string& c, bool expectLogin) {
    fs::path dir = fs::temp_directory_path() / "vpr_ui_login";
    std::error_code ec; fs::remove_all(dir, ec);
    auto http = makeFixtureHttp(std::string(VPR_FIXTURE_DIR) + "/token_ok");
    TokenStore ts(dir / "tokens.dat");
    LoginFlow lf(*http, ts);
    if(c == "ui_login_ok") {
        auto r = lf.onNavigate("https://remoteplay.dl.playstation.net/remoteplay/redirect?code=v3.TEST", 1764680000);
        auto t = ts.load();
        bool ok = r.step == LoginStep::Done && t && !t->access.empty();
        std::printf("login=%s\n", ok ? "ok" : "bad");
        return ok ? 0 : 2;
    }
    if(c == "ui_login_nocode") {
        auto r = lf.onNavigate("https://remoteplay.dl.playstation.net/remoteplay/redirect?error=access_denied", 1764680000);
        bool loggedIn = r.step == LoginStep::Done || ts.load().has_value();
        std::printf("login=%s error=%d\n", r.step == LoginStep::Failed ? "failed" : "bad", r.error.empty() ? 0 : 1);
        if(expectLogin) return loggedIn ? 0 : 2;
        return r.step == LoginStep::Failed ? 0 : 2;
    }
    // ui_login_passthrough: 로그인 화면·다른 주소는 손대지 않는다
    bool ok = lf.onNavigate(loginUrl(), 1).step == LoginStep::Continue
           && lf.onNavigate("https://my.account.sony.com/central/signin/?x=1", 1).step == LoginStep::Continue
           && lf.onNavigate("https://remoteplay.dl.playstation.net/other?code=zzz", 1).step == LoginStep::Continue
           && !ts.load().has_value();
    std::printf("login=%s\n", ok ? "ok" : "bad");
    return ok ? 0 : 2;
}
int uiSettingsCase(const std::string& c, bool expectCustom) {
    fs::path dir = fs::temp_directory_path() / "vpr_ui_settings";
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    auto file = dir / "settings.json";
    if(c == "ui_settings_roundtrip") {
        AppSettings s; s.duid = "AbCdEf0123456789"; s.runAtLogin = true; s.autoStart = true;
        bool saved = s.save(file);
        auto r = AppSettings::load(file);
        AppSettings bad; bad.duid = "not hex!";
        bool rejected = !bad.save(dir / "bad.json");
        bool ok = saved && r == s && rejected;
        std::printf("settings=%s\n", ok ? "ok" : "bad");
        return ok ? 0 : 2;
    }
    if(c == "ui_settings_corrupt") {
        { std::ofstream f(file, std::ios::binary); f << "{\"duid\": \"zz-not-hex\", \"runAtLogin\": \"yes\", broken"; }
        auto r = AppSettings::load(file);
        bool isDefault = r == AppSettings{};
        std::printf("settings=%s\n", isDefault ? "default" : "custom");
        if(expectCustom) return isDefault ? 2 : 0;
        return isDefault ? 0 : 2;
    }
    auto r = AppSettings::load(dir / "nope.json");
    bool ok = r == AppSettings{};
    std::printf("settings=%s\n", ok ? "ok" : "bad");
    return ok ? 0 : 2;
}

// 같은 폴더의 VeyraRelay.exe 를 띄워 표준출력을 읽는다
struct Proc { HANDLE proc = nullptr, out = nullptr; };
Proc launch(const std::wstring& cmd) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd, wr; CreatePipe(&rd, &wr, &sa, 0); SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof si}; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd;
    Proc p;
    if(CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) { CloseHandle(pi.hThread); p.proc = pi.hProcess; }
    CloseHandle(wr); p.out = rd;
    return p;
}
std::string readAll(HANDLE h) { std::string s; char b[512]; DWORD n; while(ReadFile(h, b, sizeof b, &n, nullptr) && n) s.append(b, n); return s; }
std::string readLine(HANDLE h) { std::string s; char ch; DWORD n; while(ReadFile(h, &ch, 1, &n, nullptr) && n) { if(ch == '\n') break; s += ch; } return s; }
int uiAppSingleInstanceCase() {
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring exe = (fs::path(self).parent_path() / L"VeyraRelay.exe").wstring();
    Proc first = launch(L"\"" + exe + L"\" --selftest --hold-ms 4000");
    if(!first.proc) { std::puts("error=launch first"); return 2; }
    std::string l1 = readLine(first.out);           // 첫 인스턴스가 창을 만들고 붙잡은 뒤
    Proc second = launch(L"\"" + exe + L"\" --selftest");
    if(!second.proc) { std::puts("error=launch second"); return 2; }
    bool quick = WaitForSingleObject(second.proc, 3000) == WAIT_OBJECT_0;
    std::string l2 = readAll(second.out);
    DWORD rc2 = 99; GetExitCodeProcess(second.proc, &rc2);
    WaitForSingleObject(first.proc, 10000);
    DWORD rc1 = 99; GetExitCodeProcess(first.proc, &rc1);
    bool ok = l1.find("selftest=ok") != std::string::npos && quick && rc2 == 3 && l2.find("selftest=second-instance") != std::string::npos && rc1 == 0;
    std::printf("single=%s first=[%s] second_rc=%lu first_rc=%lu\n", ok ? "ok" : "bad", l1.c_str(), rc2, rc1);
    CloseHandle(first.proc); CloseHandle(first.out); CloseHandle(second.proc); CloseHandle(second.out);
    return ok ? 0 : 2;
}
}
int main(int argc, char** argv) {
    if(argc < 2) { std::puts("usage: vpr_tests <case> [--dir DIR]"); return 1; }
    std::string c = argv[1];
    fs::path dir = arg(argc, argv, "--dir", (fs::temp_directory_path() / "vpr_profile_test").string());
    std::error_code ec;
    if(c == "ctrl_recrypt") {
        ChiakiRPCrypt rp; std::uint8_t nonce[16], morning[16];
        for(int i = 0; i < 16; ++i) { nonce[i] = std::uint8_t(0x10 + i); morning[i] = std::uint8_t(0xa0 + i); }
        chiaki_rpcrypt_init_auth(&rp, CHIAKI_TARGET_PS5_1, nonce, morning);
        const std::uint8_t plain[4] = {0x00, 0x00, 0x00, 0x00};
        std::uint8_t msg[12] = {0x00, 0x00, 0x00, 0x04, 0x09, 0x10, 0x00, 0x00};
        chiaki_rpcrypt_encrypt(&rp, 5, plain, msg + 8, 4);           // Veyra(LAN): 카운터 5
        bool okCall = recryptCtrlMessage(&rp, 5, msg, sizeof msg);
        std::uint8_t back[4]; chiaki_rpcrypt_decrypt(&rp, 6, msg + 8, back, 4);   // PS5(PSN): 카운터 6 으로 푼다
        bool same = std::memcmp(back, plain, 4) == 0;
        std::uint8_t bad[12] = {0x00, 0x00, 0x00, 0x09, 0x09, 0x10, 0x00, 0x00};
        bool rejectShort = !recryptCtrlMessage(&rp, 5, bad, sizeof bad) && !recryptCtrlMessage(nullptr, 5, msg, sizeof msg);
        bool rejectToNull = !recryptCtrlMessageTo(nullptr, 5, 7, msg, sizeof msg);
        if(!rejectToNull) { std::printf("recryptTo null not rejected\n"); return 1; }
        std::string req = "GET /sie/ps5/rp/sess/ctrl HTTP/1.1\r\nHost: x\r\nRP-Auth: a\r\nRP-Version: 1.0\r\nRP-Did: b\r\nRP-OSType: c\r\nRP-ConPath: 1\r\nRP-StartBitrate: d\r\nRP-StreamingType: e\r\n\r\n";
        bool countOk = countEncryptedCtrlHeaders(req) == 5 && countEncryptedCtrlHeaders("GET / HTTP/1.1\r\n\r\n") == 0;
        std::uint8_t nn[16];
        bool nonceOk = parseRpNonce("HTTP/1.1 200 OK\r\nRP-Nonce: EBESExQVFhcYGRobHB0eHw==\r\n\r\n", nn) && nn[0] == 0x10 && nn[15] == 0x1f
                       && !parseRpNonce("HTTP/1.1 200 OK\r\n\r\n", nn) && !parseRpNonce("HTTP/1.1 200 OK\r\nRP-Nonce: AAAA\r\n\r\n", nn);
        bool ok = okCall && same && rejectShort && countOk && nonceOk;
        std::printf("recrypt=%s call=%d same=%d reject=%d count=%d nonce=%d\n", ok ? "ok" : "bad", okCall, same, rejectShort, countOk, nonceOk);
        return ok ? 0 : 2;
    }
    if(c == "sess_rewrite") {
        std::string req = "GET /sie/ps5/rp/sess/init HTTP/1.1\r\nHost: 127.0.0.1:9295\r\nUser-Agent: remoteplay Windows\r\nConnection: close\r\nContent-Length: 0\r\nRP-Registkey: 6138653166356364\r\nRp-Version: 1.0\r\n\r\n";
        int km = 9;
        auto out = rewriteSessionHeaders(req, "192.168.0.78:9295", "6138653166356364", &km);
        bool hostOk = out.find("\r\nHost: 192.168.0.78:9295\r\n") != std::string::npos && out.find("127.0.0.1") == std::string::npos;
        bool keep = out.find("Rp-Version: 1.0\r\n\r\n") != std::string::npos && out.rfind("GET /sie/ps5/rp/sess/init HTTP/1.1\r\n", 0) == 0;
        int km2 = 9;
        auto out2 = rewriteSessionHeaders(req, "", "6161616161616161", &km2);
        bool keyOk = km == 1 && km2 == 0 && out2.find("RP-Registkey: 6161616161616161\r\n") != std::string::npos && out2.find("Host: 127.0.0.1:9295") != std::string::npos;
        int km3 = 9;
        auto out3 = rewriteSessionHeaders("garbage", "1.2.3.4:1", "aa", &km3);
        bool badOk = out3 == "garbage" && km3 == -1;
        bool ok = hostOk && keep && keyOk && badOk;
        std::printf("rewrite=%s host=%d keep=%d key=%d bad=%d\n", ok ? "ok" : "bad", hostOk, keep, keyOk, badOk);
        return ok ? 0 : 2;
    }
    if(c == "profile_roundtrip") {
        fs::remove_all(dir, ec);
        auto p = sample();
        auto w = writeVeyraProfile(p, dir);
        if(!w.ok) { std::printf("error=%s\n", w.error.c_str()); return 2; }
        auto r = readVeyraProfile(w.path);
        bool same = r && r->host == p.host && r->accountId == p.accountId && r->registrationKey == p.registrationKey
                    && r->sessionKey == p.sessionKey && r->consoleId == p.consoleId && r->width == 1920 && r->fps == 60;
        // Veyra 평문 배치: 헤더 28 + 자격 40 + host + viewOnly + len + consoleId
        bool layout = serializeProfile(p).size() == 28 + 40 + 9 + 2 + 12;
        std::printf("roundtrip=%s layout=%s file=%s\n", same ? "ok" : "bad", layout ? "ok" : "bad", w.path.filename().string().c_str());
        return same && layout ? 0 : 2;
    }
    if(c == "profile_keeps_existing") {
        fs::remove_all(dir, ec); fs::create_directories(dir, ec);
        auto existing = dir / "0123456789abcdef0123456789abcdef.dat";
        { std::ofstream f(existing, std::ios::binary); f << "EXISTING-LAN-PROFILE"; }
        auto w = writeVeyraProfile(sample(), dir);
        std::ifstream f(existing, std::ios::binary); std::string s((std::istreambuf_iterator<char>(f)), {});
        bool untouched = w.ok && w.path != existing && s == "EXISTING-LAN-PROFILE";
        std::printf("existing=%s\n", untouched ? "untouched" : "changed");
        return untouched ? 0 : 2;
    }
    if(c == "profile_rejects_bad_host") {
        auto p = sample(); p.host = "bad host!";
        auto w = writeVeyraProfile(p, dir);
        std::printf("rejected=%d\n", w.ok ? 0 : 1);
        return w.ok ? 0 : 2; // 거부되면 실패 종료 → ctest WILL_FAIL
    }
    if(c.rfind("data_bridge", 0) == 0) {
        bool expectForward = false; for(int i = 2; i < argc; ++i) if(std::string(argv[i]) == "--expect-forward") expectForward = true;
        return dataBridgeCase(c, expectForward);
    }
    if(c.rfind("regist_rudp", 0) == 0) return registCase(c);
    if(c == "serve_port_busy") return servePortBusyCase();
    if(c == "ui_app_single_instance") return uiAppSingleInstanceCase();
    if(c.rfind("ui_", 0) == 0) {
        auto flag = [&](const char* f) { for(int i = 2; i < argc; ++i) if(std::string(argv[i]) == f) return true; return false; };
        if(c.rfind("ui_status_", 0) == 0) return uiStatusCase(c, flag("--expect-running"));
        if(c.rfind("ui_relay_", 0) == 0) return uiRelayCase(c, flag("--expect-ready"));
        if(c.rfind("ui_login_", 0) == 0) return uiLoginCase(c, flag("--expect-login"));
        if(c.rfind("ui_settings_", 0) == 0) return uiSettingsCase(c, flag("--expect-custom"));
    }
    if(c.rfind("tokens_", 0) == 0) {
        bool expectLoad = false; for(int i = 2; i < argc; ++i) if(std::string(argv[i]) == "--expect-load") expectLoad = true;
        return tokensCase(c, expectLoad);
    }
    if(c.rfind("rudp_transport", 0) == 0) {
        bool expectSend = false; for(int i = 2; i < argc; ++i) if(std::string(argv[i]) == "--expect-send") expectSend = true;
        return rudpTransportCase(c, expectSend);
    }
    if(c.rfind("discovery_", 0) == 0) {
        bool expectReply = false; for(int i = 2; i < argc; ++i) if(std::string(argv[i]) == "--expect-reply") expectReply = true;
        return discoveryCase(c, expectReply);
    }
    if(c.rfind("ctrl_bridge", 0) == 0) {
        bool expectAccept = false; for(int i = 2; i < argc; ++i) if(std::string(argv[i]) == "--expect-accept") expectAccept = true;
        return ctrlBridgeCase(c, expectAccept);
    }
    std::printf("unknown case %s\n", c.c_str());
    return 1;
}
