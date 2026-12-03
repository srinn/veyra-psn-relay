#include "DataBridge.h"
#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cstring>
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
vpr_sock bindUdp(const std::string& ip, std::uint16_t port) {
    vpr_sock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if(s == INVALID_SOCKET) return s;
    int buf = 4 << 20;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof buf);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
    if(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { VPR_CLOSE(s); return INVALID_SOCKET; }
    return s;
}
bool sameAddr(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }
}

void percentilesUs(std::vector<std::uint32_t> ns, double& p50, double& p99) {
    p50 = p99 = 0; if(ns.empty()) return;
    std::sort(ns.begin(), ns.end());
    p50 = ns[ns.size() / 2] / 1000.0;
    p99 = ns[std::min(ns.size() - 1, ns.size() * 99 / 100)] / 1000.0;
}

DataBridge::DataBridge(vpr_sock remote, const sockaddr_in& peer, const std::string& ip, std::uint16_t streamPort, std::uint16_t senkushaPort)
    : remote_(remote), peer_(peer) {
    local_[0] = bindUdp(ip, streamPort);
    local_[1] = bindUdp(ip, senkushaPort);
    ok_ = local_[0] != INVALID_SOCKET && local_[1] != INVALID_SOCKET && remote_ != INVALID_SOCKET;
}
DataBridge::~DataBridge() { for(auto s : local_) if(s != INVALID_SOCKET) VPR_CLOSE(s); }

void DataBridge::traceOne(const char* dir, int port, const char* b, int n) {
    if(traceLeft_ <= 0 || !trace_) return;
    --traceLeft_;
    char line[160]; int k = std::snprintf(line, sizeof line, "data %s p=%s n=%d", dir, port == 0 ? "stream" : port == 1 ? "senkusha" : "-", n);
    for(int j = 0; j < n && j < 16 && k < int(sizeof line) - 4; ++j) k += std::snprintf(line + k, sizeof line - k, " %02x", unsigned(static_cast<unsigned char>(b[j])));
    trace_(line);
}

void DataBridge::flushPending(bool byTimeout) {
    std::size_t n = pending_.size();
    for(auto& pk : pending_) {
        sendto(remote_, pk.data(), int(pk.size()), 0, reinterpret_cast<const sockaddr*>(&peer_), sizeof peer_);
        ++stats_.up;
        if(pkt_) pkt_(0, pk.data(), int(pk.size()));
    }
    pending_.clear();
    released_.store(true);
    if(trace_) { char l[96]; std::snprintf(l, sizeof l, "data stream gate released by=%s held=%zu", byTimeout ? "timeout" : "ps5_ack", n); trace_(l); }
}

void DataBridge::pump(std::atomic<bool>& stop) {
    if(!ok_) return;
    alignas(16) char buf[2048];
    using clk = std::chrono::steady_clock;
    while(!stop.load(std::memory_order_relaxed)) {
        fd_set rd; FD_ZERO(&rd);
        FD_SET(remote_, &rd); FD_SET(local_[0], &rd); FD_SET(local_[1], &rd);
        if(!pending_.empty()) {
            bool ack = released_.load();
            if(ack || clk::now() - gateStart_ > std::chrono::milliseconds(2000)) flushPending(!ack);
        }
        timeval tv{0, pending_.empty() ? 200000 : 1000};
        int maxfd = 0;
#ifndef _WIN32
        maxfd = std::max({int(remote_), int(local_[0]), int(local_[1])}) + 1;
#endif
        if(select(maxfd, &rd, nullptr, nullptr, &tv) <= 0) continue;
        // Veyra → PS5: 받은 그대로 보낸다
        for(int i = 0; i < 2; ++i) {
            if(!FD_ISSET(local_[i], &rd)) continue;
            sockaddr_in from{}; socklen_t fl = sizeof from;
            int n = recvfrom(local_[i], buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if(n <= 0) continue;
            auto t0 = clk::now();
            client_[i] = from; haveClient_[i] = true; phase_ = i;
            if(i == 0 && !streamSeen_) { streamSeen_ = true; if(onStream_) onStream_(); }
            if(i == 0 && gate_ && !released_.load()) {
                if(pending_.empty()) gateStart_ = clk::now();
                if(pending_.size() < 256) pending_.emplace_back(buf, std::size_t(n));
                traceOne("hold", i, buf, n);
                continue;
            }
            sendto(remote_, buf, n, 0, reinterpret_cast<const sockaddr*>(&peer_), sizeof peer_);
            ++stats_.up;
            traceOne("up", i, buf, n);
            if(i == 0 && pkt_) pkt_(0, buf, n);
            if(stats_.forwardNs.size() < 200000) stats_.forwardNs.push_back(std::uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now() - t0).count()));
        }
        // PS5 → Veyra: 마지막으로 말한 로컬 포트의 주인에게
        if(FD_ISSET(remote_, &rd)) {
            sockaddr_in from{}; socklen_t fl = sizeof from;
            int n = recvfrom(remote_, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if(n <= 0) continue;
            auto t0 = clk::now();
            // 스트림 전환 뒤 PS5 가 보내는 것은 모두 스트림이다(senkusha 쪽으로 돌아가는 일이 없게)
            int dst = streamSeen_ ? 0 : phase_;
            if(!sameAddr(from, peer_) || !haveClient_[dst]) { ++stats_.dropped; traceOne("drop", -1, buf, n); continue; }
            sendto(local_[dst], buf, n, 0, reinterpret_cast<const sockaddr*>(&client_[dst]), sizeof client_[dst]);
            traceOne("down", dst, buf, n);
            if(dst == 0 && pkt_) pkt_(1, buf, n);
            ++stats_.down;
            if(stats_.forwardNs.size() < 200000) stats_.forwardNs.push_back(std::uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now() - t0).count()));
        }
    }
}
}
