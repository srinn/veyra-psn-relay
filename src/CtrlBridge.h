#pragma once
// 공식 Veyra 의 TCP 9295(세션 요청 HTTP·ctrl 흐름)를 PSN 경로의 RUDP 로 넘긴다.
// 바이트는 LAN 과 같고 통로만 다르다 — 내용은 손대지 않고, TCP 흐름을 메시지 단위로 잘라 보낸다.
#include "DataBridge.h" // vpr_sock
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace vpr {
enum class CtrlKind { SessionHttp, CtrlHttp, CtrlMsg, SwitchToStream };

// RUDP 쪽 통로. 실제 구현은 chiaki rudp_t 를 감싼다(003.002), 시험은 가짜를 쓴다.
class CtrlTransport {
public:
    virtual ~CtrlTransport() = default;
    virtual bool send(CtrlKind k, const std::uint8_t* d, std::size_t n) = 0;
    // >0 받은 바이트, 0 시간 초과, <0 끊김
    virtual int recv(std::uint8_t* buf, std::size_t cap, int timeoutMs) = 0;
};

struct CtrlBridgeStats {
    std::atomic<std::uint64_t> sessionReqs{0}, ctrlReqs{0}, ctrlMsgs{0}, down{0}, rejected{0}, switches{0};
};

class CtrlBridge {
public:
    CtrlBridge(CtrlTransport& t, const std::string& bindIp = "127.0.0.1", std::uint16_t port = 9295);
    ~CtrlBridge();
    CtrlBridge(const CtrlBridge&) = delete; CtrlBridge& operator=(const CtrlBridge&) = delete;
    bool ok() const { return ok_; }
    // stop 이 true 가 될 때까지 Veyra 의 연결을 차례로 받는다
    void pump(std::atomic<bool>& stop);
    // 스트림 시작 직전(데이터 중계가 9296 첫 패킷을 볼 때) 부른다. 세션마다 한 번만 보낸다
    bool notifyStreamStart();
    const CtrlBridgeStats& stats() const { return stats_; }
    bool clientActive() const { return clientActive_.load(); }
    static constexpr std::size_t kMaxHead = 16384;     // HTTP 머리 상한
    static constexpr std::uint32_t kMaxCtrl = 1 << 20; // ctrl 메시지 본문 상한
private:
    enum class Mode { Head, CtrlBody };
    void serveClient(vpr_sock c, std::atomic<bool>& stop);
    // 쌓인 바이트에서 완성된 메시지를 보낸다. 규칙을 어기면 false(연결을 끊는다)
    bool drain(std::string& in, Mode& mode);
    bool forward(CtrlKind k, const char* d, std::size_t n);
    CtrlTransport& t_;
    vpr_sock listen_;
    vpr_sock client_;
    std::mutex clientMu_, sendMu_;
    std::atomic<bool> switched_{false};
    std::atomic<bool> clientActive_{false};
    bool ok_ = false;
    CtrlBridgeStats stats_;
};
}
