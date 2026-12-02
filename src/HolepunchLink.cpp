#include "HolepunchLink.h"
#include "Json.h"
#include <chiaki/log.h>
#include <chiaki/remote/holepunch.h>
#include <chiaki/remote/rudp.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <sstream>
#include <thread>

namespace vpr {
namespace {
ChiakiLog* sharedLog() {
    static ChiakiLog log;
    static bool init = (chiaki_log_init(&log, CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO, chiaki_log_cb_print, nullptr), true);
    (void)init; return &log;
}
int hexv(char c) { if(c >= '0' && c <= '9') return c - '0'; if(c >= 'a' && c <= 'f') return c - 'a' + 10; if(c >= 'A' && c <= 'F') return c - 'A' + 10; return -1; }
}

std::vector<std::uint8_t> parseDuid(const std::string& h) {
    std::vector<std::uint8_t> out;
    if(h.empty() || h.size() % 2 || h.size() > 2 * (CHIAKI_DUID_STR_SIZE - 1)) return out;
    for(std::size_t i = 0; i < h.size(); i += 2) {
        int a = hexv(h[i]), b = hexv(h[i + 1]);
        if(a < 0 || b < 0) return {};
        out.push_back(std::uint8_t(a * 16 + b));
    }
    return out;
}

HolepunchLink::~HolepunchLink() {
    if(rudp_) chiaki_rudp_fini(rudp_);
    if(session_) chiaki_holepunch_session_fini(session_);
}

LinkResult HolepunchLink::open(const LinkOptions& o) {
    LinkResult r;
    if(o.accessToken.empty()) { r.error = "no PSN token; login first"; r.stage = "input"; return r; }
    auto duid = parseDuid(o.duidHex);
    if(o.duidHex.empty() || (!o.dryRun && duid.empty())) { r.error = "invalid duid"; r.stage = "input"; return r; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(o.timeoutMs);

    if(o.dryRun) {
        // 신호 서버 응답만 흉내 낸다: answer 가 오면 준비 완료, 없으면 상한까지 기다렸다 실패
        std::ifstream f(o.fixtureDir + "/session.json", std::ios::binary);
        std::stringstream ss; ss << f.rdbuf();
        JsonDoc doc(ss.str());
        auto sid = doc.ok() ? jsonString(doc.root(), "sessionId") : std::nullopt;
        auto answer = doc.ok() ? jsonString(doc.root(), "answer") : std::nullopt;
        if(!sid) { r.error = "session create failed"; r.stage = "create"; return r; }
        if(!answer) {
            while(std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            r.error = "console did not answer before timeout"; r.stage = "punch"; return r;
        }
        r.ok = true; r.stage = "prepared"; return r;
    }

    session_ = chiaki_holepunch_session_init(o.accessToken.c_str(), sharedLog());
    if(!session_) { r.error = "holepunch init"; r.stage = "init"; return r; }
    // 신호·구멍 뚫기는 오래 걸릴 수 있어 상한을 넘기면 취소한다
    std::atomic<int> step{0};
    auto work = std::async(std::launch::async, [&]() -> ChiakiErrorCode {
        ChiakiErrorCode e = chiaki_holepunch_upnp_discover(session_);
        if(e != CHIAKI_ERR_SUCCESS) return e;
        step = 1; e = chiaki_holepunch_session_create(session_);
        if(e != CHIAKI_ERR_SUCCESS) return e;
        step = 2; e = chiaki_holepunch_session_start(session_, duid.data(), CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5);
        if(e != CHIAKI_ERR_SUCCESS) return e;
        step = 3; return chiaki_holepunch_session_punch_hole(session_, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
    });
    if(work.wait_until(deadline) != std::future_status::ready) {
        chiaki_holepunch_main_thread_cancel(session_, true);
        work.wait();
        static const char* names[] = {"upnp", "create", "start", "punch"};
        r.error = "timeout"; r.stage = names[step.load()]; return r;
    }
    if(auto e = work.get(); e != CHIAKI_ERR_SUCCESS) {
        static const char* names[] = {"upnp", "create", "start", "punch"};
        r.error = chiaki_error_string(e); r.stage = names[step.load()]; return r;
    }
    rudp_ = chiaki_rudp_init(chiaki_get_holepunch_sock(session_, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL), sharedLog());
    if(!rudp_) { r.error = "rudp init"; r.stage = "rudp"; return r; }
    r.ok = true; r.stage = "open";
    return r;
}

bool HolepunchLink::rudpHandshake(std::uint16_t& remoteCounter) {
    if(!rudp_) return false;
    RudpMessage m;
    if(chiaki_rudp_send_recv(rudp_, &m, nullptr, 0, 0, INIT_REQUEST, INIT_RESPONSE, 8, 3) != CHIAKI_ERR_SUCCESS) return false;
    std::vector<std::uint8_t> init(m.data + 8, m.data + m.data_size);
    chiaki_rudp_message_pointers_free(&m);
    if(chiaki_rudp_send_recv(rudp_, &m, init.data(), init.size(), 0, COOKIE_REQUEST, COOKIE_RESPONSE, 2, 3) != CHIAKI_ERR_SUCCESS) return false;
    remoteCounter = m.remote_counter;
    chiaki_rudp_message_pointers_free(&m);
    return true;
}

bool HolepunchLink::punchData() {
    if(!session_) return false;
    if(holepunch_session_create_offer(session_) != CHIAKI_ERR_SUCCESS) return false;
    return chiaki_holepunch_session_punch_hole(session_, CHIAKI_HOLEPUNCH_PORT_TYPE_DATA) == CHIAKI_ERR_SUCCESS;
}
}
