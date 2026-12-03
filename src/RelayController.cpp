#include "RelayController.h"
#include <chrono>

namespace vpr {
bool RelayController::start(ServeOptions o) {
    if(running_.exchange(true)) return false;
    if(th_.joinable()) th_.join(); // 지난 실행이 끝난 스레드
    stop_ = false; userStop_ = false; wakeNow_ = false; endNow_ = false;
    o.wakeNow = &wakeNow_; o.endNow = &endNow_;
    { std::lock_guard<std::mutex> l(mu_); status_.reset(); }
    auto userCb = o.onLine;
    o.onLine = [this, userCb](const std::string& line) {
        StatusView v;
        { std::lock_guard<std::mutex> l(mu_); status_.feed(line); v = status_.view(); }
        if(userCb) userCb(line);
        if(cb_) cb_(line, v);
    };
    th_ = std::thread([this, o] {
        do {
            auto ts = std::chrono::steady_clock::now();
            runServe(o, stop_);
            // 바로 실패한 경우(포트 막힘 등)는 빙빙 돌지 않게 멈춘다
            if(std::chrono::steady_clock::now() - ts < std::chrono::seconds(2)) break;
            if(userStop_.load() || !o.autoWait) break;
            stop_ = false; // 세션이 스스로 끝났다(Veyra 끊김 등) → 다시 대기
        } while(true);
        running_ = false;
        if(cb_) { StatusView v; { std::lock_guard<std::mutex> l(mu_); v = status_.view(); } cb_("", v); }
    });
    return true;
}

void RelayController::stop() {
    userStop_ = true; stop_ = true;
    if(th_.joinable()) th_.join();
    running_ = false;
}
}

namespace vpr {
bool RelayController::stopFor(int ms) {
    userStop_ = true; stop_ = true;
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while(running_.load() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if(running_.load()) { if(th_.joinable()) th_.detach(); cb_ = nullptr; return false; }
    if(th_.joinable()) th_.join();
    return true;
}
}
