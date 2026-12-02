#pragma once
// PSN 경로 재등록: 홀펀칭 세션의 등록 정보(data1·data2·custom_data1)로 RUDP 위에서 PS5 에 다시 등록해
// 이번 키(regist key·morning)를 받는다. chiaki regist.c 의 holepunch_info 경로를 그대로 쓴다(PIN 없음).
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct session_t;
struct rudp_t;

namespace vpr {
// chiaki ChiakiRegisteredHost 에서 우리가 쓰는 칸
struct RegistHostData {
    char rpRegistKey[16] = {};       // 0 으로 채운 ASCII
    std::uint8_t rpKey[16] = {};     // morning
    std::uint32_t rpKeyType = 0;
    std::uint8_t serverMac[6] = {};
    char nickname[0x20] = {};
};
enum class RegistOutcome { Success, Failed, Canceled };
using RegistDone = std::function<void(RegistOutcome, const RegistHostData*)>;

// 등록을 실제로 하는 쪽. 실제는 chiaki_regist_start, 시험은 가짜가 응답을 만든다
class RegistBackend {
public:
    virtual ~RegistBackend() = default;
    // done 은 다른 스레드에서 한 번 불린다
    virtual bool start(const std::array<std::uint8_t, 8>& accountId, RegistDone done) = 0;
    virtual void stop() = 0;
};
// HolepunchLink::open 이 끝난 세션·RUDP 를 받는다(INIT/COOKIE 는 chiaki 등록 스레드가 한다)
std::unique_ptr<RegistBackend> makeChiakiRegistBackend(session_t* session, rudp_t* rudp);

struct RegistKeys {
    std::array<std::uint8_t, 16> registKey{};
    std::array<std::uint8_t, 16> morning{};
    std::uint32_t keyType = 0;
    std::string mac;       // 12자 소문자 16진수
    std::string nickname;
};
struct RegistOptions {
    std::array<std::uint8_t, 8> accountId{};
    bool haveAccount = false;
    int timeoutMs = 15000;
};
struct RegistResult { bool ok = false; std::string error; RegistKeys keys; long long elapsedMs = 0; };

// 10진 PSN 계정 ID → chiaki 가 쓰는 8바이트 리틀엔디언. 틀리면 false
bool parseAccountId(const std::string& dec, std::array<std::uint8_t, 8>& out);

class PsnRegist {
public:
    explicit PsnRegist(RegistBackend& b) : b_(b) {}
    RegistResult registerOverRudp(const RegistOptions& o);
private:
    RegistBackend& b_;
};
}
