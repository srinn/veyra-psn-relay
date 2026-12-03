#pragma once
#include <vector>
// CtrlBridge 의 RUDP 통로 — chiaki rudp_t 위에 PSN 경로 규칙(session.c·ctrl.c)대로 싣는다.
//  SessionHttp: INIT/COOKIE → HTTP 머리 주고받기 → ACK/FINISH
//  CtrlHttp   : INIT/COOKIE → HTTP 머리 주고받기 → ACK, 그 뒤로 ctrl 수신을 연다
//  CtrlMsg    : CTRL_MESSAGE(0x0230)    SwitchToStream: switch-to-stream 메시지
#include "CtrlBridge.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <functional>
#include <array>
#include <cstdint>
#include <string>

struct rudp_t;

namespace vpr {
// PSN 경로 세션 요청 머리 고치기(chiaki session.c 와 같게): Host 를 PS5 선택 주소:ctrl 포트로,
// RP-Registkey 를 이번 재등록 키로 바꾼다. keyMatched 에는 원래 키가 이번 키와 같았는지 넣는다(-1 = 머리 없음).
// PSN 경로 ctrl 암호 카운터 보정(chiaki ctrl.c 1347행: PS5+RUDP 면 ctrl 요청 뒤 crypt_counter_local 을 한 칸 건너뛴다).
// Veyra(LAN 규칙)가 counter 로 암호화한 ctrl 메시지(머리 8 + payload)를 counter+1 로 다시 암호화한다. rpcrypt 는 ChiakiRPCrypt*
bool recryptCtrlMessageTo(void* rpcrypt, std::uint64_t from, std::uint64_t to, std::uint8_t* msg, std::size_t n);
bool recryptCtrlMessage(void* rpcrypt, std::uint64_t counter, std::uint8_t* msg, std::size_t n);
// ctrl 요청 머리 중 암호화된 RP 머리(Auth·Did·OSType·StartBitrate·StreamingType) 수 = Veyra 가 쓴 카운터 수
int countEncryptedCtrlHeaders(const std::string& req);
// 세션 응답의 RP-Nonce(base64 16바이트)
bool parseRpNonce(const std::string& resp, std::uint8_t out[16]);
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
    // regist 로 받은 morning(ctrl 암호 보정에 쓴다)
    void setMorning(const std::array<std::uint8_t, 16>& m) { morning_ = m; haveMorning_ = true; }
    // 진단: BIG 패킷 안의 Base64 런치스펙을 rpcrypt(카운터 0)로 풀어 JSON 으로 돌려준다. 못 찾으면 빈 문자열
    std::string decodeLaunchSpec(const std::uint8_t* p, std::size_t n) const;
    // PS5 가 switch-to-stream 을 받아들였다(ctrl 0x34)고 알릴 곳. 원본은 이 ACK 를 받은 뒤에야 스트림 takion 을 연다
    void setSwitchAckHook(std::function<void()> f) { std::lock_guard<std::mutex> l(hookMu_); onSwitchAck_ = std::move(f); }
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
    std::array<std::uint8_t, 16> morning_{}, nonce_{};
    bool haveMorning_ = false, haveNonce_ = false, cryptReady_ = false;
    void* rpcrypt_ = nullptr;           // ChiakiRPCrypt*
    std::uint64_t veyraCounter_ = 0;
    std::mutex hookMu_;
    std::function<void()> onSwitchAck_;
    std::uint64_t droppedCtrl_ = 0;     // 실험: 넘기지 않은 Veyra ctrl 메시지 수(나가는 카운터에서 뺀다)
    std::vector<unsigned> dropTypes_;   // 실험: 넘기지 않을 ctrl 종류
    int recryptLogged_ = 0;
    std::uint64_t remoteCounter_ = 0;  // 진단: PS5→Veyra ctrl 평문 확인용
    int remoteLogged_ = 0;
};
}
