#include "DiscoveryEmu.h"
#include <cctype>
#include <map>
#include <vector>
#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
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
std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out; std::string cur;
    for(char c : s) {
        if(c == '\n') { if(!cur.empty() && cur.back() == '\r') cur.pop_back(); out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if(!cur.empty()) { if(cur.back() == '\r') cur.pop_back(); out.push_back(cur); }
    return out;
}
bool printable(const std::string& s) {
    for(unsigned char c : s) if(c < 0x20 && c != '\n' && c != '\r') return false; else if(c >= 0x7f) return false;
    return true;
}
std::string upper(std::string s) { for(auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c))); return s; }
}

DiscoveryEmu::DiscoveryEmu(DiscoveryInfo info, std::function<ConsoleState()> state, std::function<void(std::uint64_t)> onWake,
                           const std::string& ip, std::uint16_t port)
    : info_(std::move(info)), state_(std::move(state)), onWake_(std::move(onWake)), sock_(INVALID_SOCKET) {
    sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if(sock_ == INVALID_SOCKET) return;
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
    if(bind(sock_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { VPR_CLOSE(sock_); sock_ = INVALID_SOCKET; return; }
    ok_ = true;
}
DiscoveryEmu::~DiscoveryEmu() { if(sock_ != INVALID_SOCKET) VPR_CLOSE(sock_); }

std::string DiscoveryEmu::respond(const std::string& req) {
    if(req.empty() || req.size() > 2048 || !printable(req)) { ++stats_.ignored; return {}; }
    auto lines = splitLines(req);
    if(lines.empty()) { ++stats_.ignored; return {}; }
    const std::string& first = lines[0];
    bool isSrch = first == "SRCH * HTTP/1.1", isWake = first == "WAKEUP * HTTP/1.1";
    if(!isSrch && !isWake) { ++stats_.ignored; return {}; }
    std::map<std::string, std::string> h;
    for(std::size_t i = 1; i < lines.size(); ++i) {
        if(lines[i].empty()) continue;
        auto p = lines[i].find(':');
        if(p == std::string::npos || p == 0) { ++stats_.ignored; return {}; }
        h[lines[i].substr(0, p)] = lines[i].substr(p + 1);
    }
    // PS5 판이 아니면(PS4 탐색 등) 답하지 않는다
    if(h["device-discovery-protocol-version"] != kProtoPs5) { ++stats_.ignored; return {}; }
    if(isWake) {
        const std::string& cred = h["user-credential"];
        if(cred.empty() || cred.size() > 20) { ++stats_.ignored; return {}; }
        std::uint64_t v = 0;
        for(char c : cred) { if(c < '0' || c > '9') { ++stats_.ignored; return {}; } v = v * 10 + std::uint64_t(c - '0'); }
        ++stats_.wake;
        if(onWake_) onWake_(v);
        return {}; // PS5 도 깨우기에는 답하지 않는다
    }
    ++stats_.srch;
    bool ready = !state_ || state_() == ConsoleState::Ready;
    std::string r = ready ? "HTTP/1.1 200 Ok\n" : "HTTP/1.1 620 Server Standby\n";
    r += "host-id:" + upper(info_.hostId) + "\n";
    r += "host-type:PS5\n";
    r += "host-name:" + info_.hostName + "\n";
    r += "host-request-port:" + std::to_string(info_.requestPort) + "\n";
    r += std::string("device-discovery-protocol-version:") + kProtoPs5 + "\n";
    r += "system-version:" + info_.systemVersion + "\n";
    return r;
}

void DiscoveryEmu::pump(std::atomic<bool>& stop) {
    if(!ok_) return;
    char buf[2049];
    while(!stop.load(std::memory_order_relaxed) && !down_.load()) {
        fd_set rd; FD_ZERO(&rd); FD_SET(sock_, &rd);
        timeval tv{0, 100000};
        int maxfd = 0;
#ifndef _WIN32
        maxfd = int(sock_) + 1;
#endif
        if(select(maxfd, &rd, nullptr, nullptr, &tv) <= 0) continue;
        sockaddr_in from{}; socklen_t fl = sizeof from;
        int n = recvfrom(sock_, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if(n <= 0) continue;
        auto reply = respond(std::string(buf, std::size_t(n)));
        if(!reply.empty()) sendto(sock_, reply.data(), int(reply.size()), 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
    }
}
}
