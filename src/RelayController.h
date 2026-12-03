#pragma once
// 창의 [중계 켜기/끄기] 버튼 뒤: runServe 를 작업 스레드에서 돌리고 로그 줄로 상태를 갱신한다.
#include "Serve.h"
#include "ServeStatus.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace vpr {
class RelayController {
public:
    using LineCallback = std::function<void(const std::string& line, const StatusView& view)>;
    explicit RelayController(LineCallback cb = {}) : cb_(std::move(cb)) {}
    ~RelayController() { stop(); }
    RelayController(const RelayController&) = delete; RelayController& operator=(const RelayController&) = delete;
    // 이미 돌고 있으면 false(두 번 눌러도 하나만 돈다)
    bool start(ServeOptions o);
    // 멈추고 스레드가 끝날 때까지 기다린다(시험·CLI 용 — 창에서는 쓰지 않는다)
    void stop();
    // 끄라고만 알리고 곧바로 돌아온다. 끝나면 콜백이 빈 줄로 한 번 불린다(창 버튼용)
    void requestStop() { userStop_ = true; stop_ = true; }
    // 최대 ms 만 기다리고, 그래도 안 끝나면 스레드를 떼어 둔다(앱 종료용). 끝났으면 true
    bool stopFor(int ms);
    // 대기 중이면 바로 통로를 연다 / 지금 세션을 닫고 대기로
    void wakeNow() { wakeNow_ = true; }
    void endSession() { endNow_ = true; }
    bool running() const { return running_.load(); }
    StatusView view() const { std::lock_guard<std::mutex> l(mu_); return status_.view(); }
private:
    LineCallback cb_;
    std::thread th_;
    std::atomic<bool> stop_{false}, running_{false}, userStop_{false}, wakeNow_{false}, endNow_{false};
    mutable std::mutex mu_;
    ServeStatus status_;
};
}
