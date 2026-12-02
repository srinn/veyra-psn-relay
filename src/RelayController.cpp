#include "RelayController.h"

namespace vpr {
bool RelayController::start(ServeOptions o) {
    if(running_.exchange(true)) return false;
    if(th_.joinable()) th_.join(); // 지난 실행이 끝난 스레드
    stop_ = false;
    { std::lock_guard<std::mutex> l(mu_); status_.reset(); }
    auto userCb = o.onLine;
    o.onLine = [this, userCb](const std::string& line) {
        StatusView v;
        { std::lock_guard<std::mutex> l(mu_); status_.feed(line); v = status_.view(); }
        if(userCb) userCb(line);
        if(cb_) cb_(line, v);
    };
    th_ = std::thread([this, o] {
        runServe(o, stop_);
        running_ = false;
        if(cb_) { StatusView v; { std::lock_guard<std::mutex> l(mu_); v = status_.view(); } cb_("", v); }
    });
    return true;
}

void RelayController::stop() {
    stop_ = true;
    if(th_.joinable()) th_.join();
    running_ = false;
}
}
