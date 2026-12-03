#pragma once
// Veyra 가 127.0.0.1:9302 로 보내는 탐색(SRCH)·깨우기(WAKEUP)에 PS5 처럼 답한다.
// 형식은 chiaki discovery.c 와 같다(줄 끝 \n, 프로토콜 판 00030010).
#include "DataBridge.h" // vpr_sock
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace vpr {
struct DiscoveryInfo {
    std::string hostId;                 // MAC 12자 16진수(응답에는 대문자로)
    std::string hostName = "PS5";
    std::string systemVersion = "09060008";
    std::uint16_t requestPort = 997;
};
enum class ConsoleState { Ready, Standby };
struct DiscoveryStats { std::atomic<std::uint64_t> srch{0}, wake{0}, ignored{0}; };

class DiscoveryEmu {
public:
    static constexpr const char* kProtoPs5 = "00030010";
    DiscoveryEmu(DiscoveryInfo info, std::function<ConsoleState()> state, std::function<void(std::uint64_t credential)> onWake,
                 const std::string& bindIp = "127.0.0.1", std::uint16_t port = 9302);
    ~DiscoveryEmu();
    DiscoveryEmu(const DiscoveryEmu&) = delete; DiscoveryEmu& operator=(const DiscoveryEmu&) = delete;
    bool ok() const { return ok_; }
    // 요청 하나에 대한 응답 바이트. 답하지 않을 때(깨우기·형식 오류)는 빈 문자열
    std::string respond(const std::string& request);
    void pump(std::atomic<bool>& stop);
    // pump 를 빠져나오게 한다(stop 과 무관하게)
    void shutdown() { down_.store(true); }
    const DiscoveryStats& stats() const { return stats_; }
private:
    std::atomic<bool> down_{false};
    DiscoveryInfo info_;
    std::function<ConsoleState()> state_;
    std::function<void(std::uint64_t)> onWake_;
    vpr_sock sock_;
    bool ok_ = false;
    DiscoveryStats stats_;
};
}
