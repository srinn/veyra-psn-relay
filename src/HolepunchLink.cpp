#include "HolepunchLink.h"
#include "Json.h"
#include <chiaki/log.h>
#include "ChiakiLogSink.h"
#include <chiaki/remote/holepunch.h>
#include <chiaki/remote/rudp.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <sstream>
#include <thread>

namespace vpr {
namespace {
ChiakiLog* sharedLog() { return vprChiakiLog(); }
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
    // 신호·구멍 뚫기는 오래 걸릴 수 있어 상한을 넘기면 취소한다.
    // 취소가 먹히지 않아도 영원히 기다리지 않도록 작업 스레드를 떼어 두고, 늦게 끝나면 그 세션은 버린다.
    struct Shared {
        std::mutex mu; std::condition_variable cv;
        bool done = false, abandoned = false;
        ChiakiErrorCode e = CHIAKI_ERR_SUCCESS; int step = 0;
        std::function<void(const char*)> onStep;
    };
    static const char* names[] = {"upnp", "create", "start", "punch"};
    auto sh = std::make_shared<Shared>();
    sh->onStep = o.onStep;
    session_t* sess = session_;
    std::thread([sh, sess, duid] {
        auto enter = [&](int st) {
            std::lock_guard<std::mutex> l(sh->mu);
            sh->step = st;
            if(!sh->abandoned && sh->onStep) sh->onStep(names[st]);
        };
        enter(0);
        ChiakiErrorCode e = chiaki_holepunch_upnp_discover(sess);
        // UPnP 가 없어도(공유기가 지원하지 않아도) 홀펀칭은 시도한다
        enter(1); e = chiaki_holepunch_session_create(sess);
        // chiaki-ng streamsession 처럼 start 전에 ctrl 용 OFFER(후보 목록)를 만든다.
        // 빠뜨리면 punch_hole 이 비어 있는 our_offer_msg 를 보내다 죽는다(2026-12-03 집 실측).
        if(e == CHIAKI_ERR_SUCCESS) e = holepunch_session_create_offer(sess);
        if(e == CHIAKI_ERR_SUCCESS) { enter(2); e = chiaki_holepunch_session_start(sess, duid.data(), CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5); }
        if(e == CHIAKI_ERR_SUCCESS) { enter(3); e = chiaki_holepunch_session_punch_hole(sess, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL); }
        std::lock_guard<std::mutex> l(sh->mu);
        sh->e = e; sh->done = true; sh->cv.notify_all();
    }).detach();
    std::unique_lock<std::mutex> lk(sh->mu);
    bool canceled = false;
    while(!sh->done) {
        auto slice = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
        sh->cv.wait_until(lk, slice, [&] { return sh->done; });
        if(sh->done) break;
        if(o.cancel && o.cancel->load()) { canceled = true; break; }
        if(std::chrono::steady_clock::now() >= deadline) break;
    }
    if(!sh->done) {
        int st = sh->step;
        lk.unlock();
        chiaki_holepunch_main_thread_cancel(session_, true);
        lk.lock();
        if(!sh->cv.wait_for(lk, std::chrono::seconds(3), [&] { return sh->done; })) {
            sh->abandoned = true;
            session_ = nullptr; // 작업 스레드가 아직 쓰고 있으니 해제하지 않는다
        } else {
            sh->abandoned = true;
        }
        r.error = canceled ? "canceled" : "timeout"; r.stage = names[st]; return r;
    }
    sh->abandoned = true;
    if(sh->e != CHIAKI_ERR_SUCCESS) { r.error = chiaki_error_string(sh->e); r.stage = names[sh->step]; return r; }
    lk.unlock();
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
