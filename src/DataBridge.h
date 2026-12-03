#pragma once
#include <chrono>
#include <deque>
// 공식 Veyra 의 UDP(senkusha 9297·스트림 9296)를 홀펀칭 데이터 소켓 하나로 넘긴다.
// 지연 원칙(스린 방침): 감싸지 않고, 큐·재정렬 없이 받은 버퍼를 곧바로 보낸다.
#include <atomic>
#include <functional>
#include <cstdint>
#include <string>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using vpr_sock = SOCKET;
#else
#include <netinet/in.h>
using vpr_sock = int;
#endif

namespace vpr {
struct DataBridgeStats {
    std::uint64_t up = 0, down = 0, dropped = 0;
    std::vector<std::uint32_t> forwardNs; // 받은 뒤 보낼 때까지(상한 20만 개)
};
class DataBridge {
public:
    // remote: 홀펀칭 데이터 소켓(이미 PS5 쪽 주소와 구멍이 뚫린 상태), peer: PS5 쪽 주소
    DataBridge(vpr_sock remote, const sockaddr_in& peer, const std::string& bindIp = "127.0.0.1",
               std::uint16_t streamPort = 9296, std::uint16_t senkushaPort = 9297);
    ~DataBridge();
    bool ok() const { return ok_; }
    // stop 이 true 가 될 때까지 돈다
    void pump(std::atomic<bool>& stop);
    const DataBridgeStats& stats() const { return stats_; }
    // Veyra 가 스트림 포트(9296)로 첫 패킷을 보낼 때, 그 패킷을 넘기기 전에 한 번 부른다(switch-to-stream)
    void setStreamStartHook(std::function<void()> f) { onStream_ = std::move(f); }
    // 진단: 처음 maxPackets 개 패킷(방향·로컬 포트·크기·앞 16바이트)을 f 로 알린다
    void setTraceHook(std::function<void(const char*)> f, int maxPackets) { trace_ = std::move(f); traceLeft_ = maxPackets; }
    // 스트림 문: 켜면 Veyra 의 첫 스트림 패킷부터 PS5 의 switch ACK(releaseStream) 까지 붙잡아 둔다(2초 넘으면 그냥 내보낸다)
    void enableSwitchGate() { gate_ = true; }
    void releaseStream() { released_.store(true); }
    // 진단: 스트림 포트 패킷 원본(dir 0=up 1=down)
    void setPacketHook(std::function<void(int, const char*, int)> f) { pkt_ = std::move(f); }
private:
    bool gate_ = false;
    std::atomic<bool> released_{false};
    std::deque<std::string> pending_;
    std::chrono::steady_clock::time_point gateStart_{};
    void flushPending(bool byTimeout);
    std::function<void(int, const char*, int)> pkt_;
    vpr_sock remote_;
    sockaddr_in peer_{};
    vpr_sock local_[2];          // 0: 스트림, 1: senkusha
    sockaddr_in client_[2]{};    // 각 로컬 포트로 들어온 Veyra 쪽 주소
    bool haveClient_[2]{false, false};
    int phase_ = 1;              // 마지막으로 Veyra 가 보낸 로컬 포트(돌아오는 패킷 행선지)
    bool ok_ = false;
    bool streamSeen_ = false;
    std::function<void()> onStream_;
    std::function<void(const char*)> trace_;
    int traceLeft_ = 0;
    void traceOne(const char* dir, int port, const char* b, int n);
    DataBridgeStats stats_;
};
// 중앙값·p99(µs)
void percentilesUs(std::vector<std::uint32_t> ns, double& p50, double& p99);
}
