#pragma once
// PSN 세션으로 PS5 와 구멍을 뚫는다(chiaki-ng lib/src/remote/holepunch.c 사용).
#include <cstdint>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

struct session_t;
struct rudp_t;

namespace vpr {
struct LinkOptions {
    std::string accessToken;   // PSN OAuth 액세스 토큰(출력하지 않는다)
    std::string duidHex;       // 계정 콘솔 목록의 duid
    int timeoutMs = 20000;     // 전체 상한
    bool dryRun = false;       // 네트워크 없이 흐름만 검사
    std::string fixtureDir;    // dryRun 일 때 신호 응답(session.json)
    std::function<void(const char*)> onStep; // 단계가 바뀔 때(upnp·create·start·punch)
    const std::atomic<bool>* cancel = nullptr; // true 가 되면 곧바로 그만둔다(중계 끄기)
};
struct LinkResult { bool ok = false; std::string error; std::string stage; };

// 16진수 duid → 바이트. 형식이 틀리면 빈 벡터
std::vector<std::uint8_t> parseDuid(const std::string& hex);

class HolepunchLink {
public:
    HolepunchLink() = default;
    ~HolepunchLink();
    HolepunchLink(const HolepunchLink&) = delete; HolepunchLink& operator=(const HolepunchLink&) = delete;
    // 세션 생성 → UPnP → 콘솔 연결 → CTRL 구멍 → RUDP 준비
    LinkResult open(const LinkOptions& o);
    // 세션 요청·ctrl 연결 앞에 PSN 경로가 요구하는 RUDP INIT/COOKIE. 성공하면 remoteCounter 를 돌려준다
    bool rudpHandshake(std::uint16_t& remoteCounter);
    // DATA 구멍(ctrl 시작 뒤에 뚫는다)
    bool punchData();
    session_t* session() const { return session_; }
    rudp_t* rudp() const { return rudp_; }
    // 진단(native): chiaki 세션이 홀펀칭 세션을 넘겨받아 직접 끝낸다. 우리 rudp 는 FINISH 를 보내지 않게 닫지 않고 놓는다
    void release() { session_ = nullptr; rudp_ = nullptr; }
private:
    session_t* session_ = nullptr;
    rudp_t* rudp_ = nullptr;
};
}
