#include "CtrlBridge.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <thread>
#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#define VPR_CLOSE closesocket
#else
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <unistd.h>
#define VPR_CLOSE close
#define INVALID_SOCKET (-1)
#endif

namespace vpr {
namespace {
bool sendAll(vpr_sock s, const char* d, std::size_t n) {
    while(n) {
        int k = ::send(s, d, int(std::min<std::size_t>(n, 1 << 20)), 0);
        if(k <= 0) return false;
        d += k; n -= std::size_t(k);
    }
    return true;
}
int fdMax(vpr_sock s) {
#ifdef _WIN32
    (void)s; return 0;
#else
    return int(s) + 1;
#endif
}
std::size_t contentLength(const std::string& head) {
    std::string low(head.size(), '\0');
    std::transform(head.begin(), head.end(), low.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
    auto p = low.find("\r\ncontent-length:");
    if(p == std::string::npos) return 0;
    p += 17;
    while(p < low.size() && low[p] == ' ') ++p;
    std::size_t v = 0;
    while(p < low.size() && std::isdigit(static_cast<unsigned char>(low[p]))) { v = v * 10 + std::size_t(low[p] - '0'); if(v > (1u << 20)) return v; ++p; }
    return v;
}
// 지금까지 온 바이트가 HTTP 요청 머리로 시작할 수 있는가
bool maybeHttp(const std::string& in) {
    static const char* methods[] = {"GET ", "POST "};
    for(auto m : methods) {
        std::size_t k = std::min(in.size(), std::strlen(m));
        if(in.compare(0, k, m, k) == 0) return true;
    }
    return false;
}
}

CtrlBridge::CtrlBridge(CtrlTransport& t, const std::string& ip, std::uint16_t port) : t_(t), listen_(INVALID_SOCKET), client_(INVALID_SOCKET) {
    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(listen_ == INVALID_SOCKET) return;
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
#ifndef _WIN32
    int one = 1; setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    if(bind(listen_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(listen_, 4) != 0) {
        VPR_CLOSE(listen_); listen_ = INVALID_SOCKET; return;
    }
    ok_ = true;
}
CtrlBridge::~CtrlBridge() { if(listen_ != INVALID_SOCKET) VPR_CLOSE(listen_); }

bool CtrlBridge::forward(CtrlKind k, const char* d, std::size_t n) {
    std::lock_guard<std::mutex> l(sendMu_);
    return t_.send(k, reinterpret_cast<const std::uint8_t*>(d), n);
}

bool CtrlBridge::notifyStreamStart() {
    if(switched_.exchange(true)) return true;
    std::lock_guard<std::mutex> l(sendMu_);
    bool r = t_.send(CtrlKind::SwitchToStream, nullptr, 0);
    if(r) ++stats_.switches;
    return r;
}

bool CtrlBridge::drain(std::string& in, Mode& mode) {
    for(;;) {
        if(mode == Mode::Head) {
            if(in.empty()) return true;
            if(!maybeHttp(in)) return false;
            auto end = in.find("\r\n\r\n");
            if(end == std::string::npos) return in.size() <= kMaxHead;
            std::size_t headLen = end + 4;
            if(headLen > kMaxHead) return false;
            std::size_t body = contentLength(in.substr(0, headLen));
            if(body > kMaxCtrl) return false;
            if(in.size() < headLen + body) return true;
            auto lineEnd = in.find("\r\n");
            bool isCtrl = in.substr(0, lineEnd).find("/sess/ctrl") != std::string::npos;
            CtrlKind k = isCtrl ? CtrlKind::CtrlHttp : CtrlKind::SessionHttp;
            if(!forward(k, in.data(), headLen + body)) return false;
            ++(isCtrl ? stats_.ctrlReqs : stats_.sessionReqs);
            in.erase(0, headLen + body);
            if(isCtrl) mode = Mode::CtrlBody; // 이 연결의 나머지는 ctrl 메시지(머리 8바이트 + 본문)
        } else {
            if(in.size() < 8) return true;
            const auto* u = reinterpret_cast<const unsigned char*>(in.data());
            std::uint32_t len = (std::uint32_t(u[0]) << 24) | (std::uint32_t(u[1]) << 16) | (std::uint32_t(u[2]) << 8) | u[3];
            if(len > kMaxCtrl) return false;
            if(in.size() < 8 + std::size_t(len)) return true;
            if(!forward(CtrlKind::CtrlMsg, in.data(), 8 + std::size_t(len))) return false;
            ++stats_.ctrlMsgs;
            in.erase(0, 8 + std::size_t(len));
        }
    }
}

void CtrlBridge::serveClient(vpr_sock c, std::atomic<bool>& stop) {
    std::string in; Mode mode = Mode::Head;
    char buf[16384];
    while(!stop.load(std::memory_order_relaxed)) {
        fd_set rd; FD_ZERO(&rd); FD_SET(c, &rd);
        timeval tv{0, 100000};
        int r = select(fdMax(c), &rd, nullptr, nullptr, &tv);
        if(r < 0) return;
        if(r == 0) continue;
        int n = recv(c, buf, sizeof buf, 0);
        if(n <= 0) return;
        in.append(buf, std::size_t(n));
        if(!drain(in, mode)) { ++stats_.rejected; return; }
    }
}

void CtrlBridge::pump(std::atomic<bool>& stop) {
    if(!ok_) return;
    // PS5 → Veyra: RUDP 에서 받은 바이트를 지금 붙어 있는 연결에 그대로 쓴다
    std::thread down([&] {
        std::uint8_t buf[65536];
        while(!stop.load(std::memory_order_relaxed)) {
            int n = t_.recv(buf, sizeof buf, 50);
            if(n < 0) break;
            if(n == 0) continue;
            std::lock_guard<std::mutex> l(clientMu_);
            if(client_ != INVALID_SOCKET && sendAll(client_, reinterpret_cast<const char*>(buf), std::size_t(n))) ++stats_.down;
        }
    });
    while(!stop.load(std::memory_order_relaxed)) {
        fd_set rd; FD_ZERO(&rd); FD_SET(listen_, &rd);
        timeval tv{0, 100000};
        if(select(fdMax(listen_), &rd, nullptr, nullptr, &tv) <= 0) continue;
        vpr_sock c = accept(listen_, nullptr, nullptr);
        if(c == INVALID_SOCKET) continue;
        int one = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
        { std::lock_guard<std::mutex> l(clientMu_); client_ = c; }
        clientActive_ = true;
        serveClient(c, stop);
        { std::lock_guard<std::mutex> l(clientMu_); client_ = INVALID_SOCKET; }
        clientActive_ = false;
        VPR_CLOSE(c);
    }
    down.join();
}
}
