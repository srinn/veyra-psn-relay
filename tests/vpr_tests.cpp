// 단위 시험 실행기: vpr_tests <이름> [--dir 경로]
#include "ProfileWriter.h"
#include "DataBridge.h"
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
}
int main(int argc, char** argv) {
    if(argc < 2) { std::puts("usage: vpr_tests <case> [--dir DIR]"); return 1; }
    std::string c = argv[1];
    fs::path dir = arg(argc, argv, "--dir", (fs::temp_directory_path() / "vpr_profile_test").string());
    std::error_code ec;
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
    std::printf("unknown case %s\n", c.c_str());
    return 1;
}
