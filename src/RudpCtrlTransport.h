#pragma once
// CtrlBridge 의 RUDP 통로 — chiaki rudp_t 위에 PSN 경로 규칙(session.c·ctrl.c)대로 싣는다.
//  SessionHttp: INIT/COOKIE → HTTP 머리 주고받기 → ACK/FINISH
//  CtrlHttp   : INIT/COOKIE → HTTP 머리 주고받기 → ACK, 그 뒤로 ctrl 수신을 연다
//  CtrlMsg    : CTRL_MESSAGE(0x0230)    SwitchToStream: switch-to-stream 메시지
#include "CtrlBridge.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>

struct rudp_t;

namespace vpr {
// PSN 경로 세션 요청 머리 고치기(chiaki session.c 와 같게): Host 를 PS5 선택 주소:ctrl 포트로,
// RP-Registkey 를 이번 재등록 키로 바꾼다. keyMatched 에는 원래 키가 이번 키와 같았는지 넣는다(-1 = 머리 없음).
std::string rewriteSessionHeaders(const std::string& req, const std::string& hostPort, const std::string& keyHex, int* keyMatched);
class RudpCtrlTransport : public CtrlTransport {
public:
    static constexpr std::size_t kMaxCtrlMessage = 0x0FFF - 10; // chiaki_rudp_send_ctrl_message 상한
    explicit RudpCtrlTransport(rudp_t* rudp);
    ~RudpCtrlTransport() override;
    bool send(CtrlKind k, const std::uint8_t* d, std::size_t n) override;
    int recv(std::uint8_t* buf, std::size_t cap, int timeoutMs) override;
    // 시험용: INIT/COOKIE 를 건너뛴다(가짜 PS5 가 RUDP 핸드셰이크를 모를 때)
    void skipHandshakeForTest(bool v) { skipHandshake_ = v; }
    // PS5 주소:포트와 이번 regist 키(16진수). 비우면 고치지 않는다
    void setSessionRewrite(std::string hostPort, std::string keyHex) { hostPort_ = std::move(hostPort); keyHex_ = std::move(keyHex); }
private:
    bool handshake(std::uint16_t* remoteCounter = nullptr);
    bool httpExchange(const std::uint8_t* d, std::size_t n, bool isCtrl);
    void pushDown(std::string s);
    rudp_t* r_;
    std::mutex rudpMu_;                 // 소켓을 읽는 쪽은 한 번에 하나
    std::mutex qMu_; std::condition_variable qCv_;
    std::deque<std::string> q_;
    bool ctrlOpen_ = false;
    bool skipHandshake_ = false;
    void* stopPipe_ = nullptr;          // ChiakiStopPipe*
    std::string hostPort_, keyHex_;
};
}
