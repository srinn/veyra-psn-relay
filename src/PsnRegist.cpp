#include "PsnRegist.h"
#include <chiaki/log.h>
#include <chiaki/regist.h>
#include <chiaki/remote/holepunch.h>
#include <chiaki/remote/rudp.h>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>

namespace vpr {
namespace {
ChiakiLog* registLog() {
    static ChiakiLog log;
    static bool init = (chiaki_log_init(&log, CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO, chiaki_log_cb_print, nullptr), true);
    (void)init; return &log;
}
bool allZero(const std::uint8_t* p, std::size_t n) { for(std::size_t i = 0; i < n; ++i) if(p[i]) return false; return true; }

class ChiakiRegistBackend : public RegistBackend {
public:
    ChiakiRegistBackend(session_t* s, rudp_t* r) : s_(s), r_(r) {}
    ~ChiakiRegistBackend() override { stop(); }
    bool start(const std::array<std::uint8_t, 8>& acc, RegistDone done) override {
        if(!s_ || !r_) return false;
        done_ = std::move(done);
        hp_ = chiaki_get_regist_info(s_);
        ChiakiRegistInfo info{};
        info.target = CHIAKI_TARGET_PS5_1;
        info.host = nullptr;            // PSN 경로는 host 를 쓰지 않는다(그리고 strdup 하지 않은 채 free 한다)
        info.broadcast = false;
        info.psn_online_id = nullptr;
        std::memcpy(info.psn_account_id, acc.data(), acc.size());
        info.pin = 0; info.console_pin = 0;
        info.holepunch_info = &hp_;
        info.rudp = r_;
        started_ = chiaki_regist_start(&regist_, registLog(), &info, &ChiakiRegistBackend::cb, this) == CHIAKI_ERR_SUCCESS;
        return started_;
    }
    void stop() override {
        if(!started_) return;
        started_ = false;
        chiaki_regist_stop(&regist_);
        chiaki_regist_fini(&regist_);
    }
private:
    static void cb(ChiakiRegistEvent* e, void* u) {
        auto* self = static_cast<ChiakiRegistBackend*>(u);
        if(e->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && e->registered_host) {
            RegistHostData d;
            const ChiakiRegisteredHost* h = e->registered_host;
            std::memcpy(d.rpRegistKey, h->rp_regist_key, sizeof d.rpRegistKey);
            std::memcpy(d.rpKey, h->rp_key, sizeof d.rpKey);
            d.rpKeyType = h->rp_key_type;
            std::memcpy(d.serverMac, h->server_mac, sizeof d.serverMac);
            std::memcpy(d.nickname, h->server_nickname, sizeof d.nickname - 1);
            self->done_(RegistOutcome::Success, &d);
        } else {
            self->done_(e->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_CANCELED ? RegistOutcome::Canceled : RegistOutcome::Failed, nullptr);
        }
    }
    session_t* s_; rudp_t* r_;
    ChiakiHolepunchRegistInfo hp_{};
    ChiakiRegist regist_{};
    bool started_ = false;
    RegistDone done_;
};
}

std::unique_ptr<RegistBackend> makeChiakiRegistBackend(session_t* s, rudp_t* r) { return std::make_unique<ChiakiRegistBackend>(s, r); }

bool parseAccountId(const std::string& dec, std::array<std::uint8_t, 8>& out) {
    if(dec.empty() || dec.size() > 20) return false;
    unsigned long long v = 0;
    for(char c : dec) {
        if(c < '0' || c > '9') return false;
        unsigned long long d = unsigned(c - '0');
        if(v > (~0ull - d) / 10) return false;
        v = v * 10 + d;
    }
    if(v == 0) return false;
    for(int i = 0; i < 8; ++i) out[i] = std::uint8_t(v >> (8 * i));
    return true;
}

RegistResult PsnRegist::registerOverRudp(const RegistOptions& o) {
    RegistResult r;
    if(!o.haveAccount || allZero(o.accountId.data(), o.accountId.size())) { r.error = "no account id"; return r; }
    if(o.timeoutMs <= 0) { r.error = "bad timeout"; return r; }
    struct Shared {
        std::mutex mu; std::condition_variable cv;
        bool done = false; RegistOutcome outcome = RegistOutcome::Failed; RegistHostData data;
    };
    auto sh = std::make_shared<Shared>(); // 시간 초과 뒤 늦게 오는 콜백도 안전하게
    auto t0 = std::chrono::steady_clock::now();
    if(!b_.start(o.accountId, [sh](RegistOutcome out, const RegistHostData* d) {
           std::lock_guard<std::mutex> l(sh->mu);
           if(sh->done) return;
           sh->outcome = out; if(d) sh->data = *d; sh->done = true; sh->cv.notify_all();
       })) { r.error = "regist start"; return r; }
    bool finished;
    {
        std::unique_lock<std::mutex> l(sh->mu);
        finished = sh->cv.wait_for(l, std::chrono::milliseconds(o.timeoutMs), [&] { return sh->done; });
    }
    r.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    if(!finished) { b_.stop(); r.error = "regist timeout"; return r; }
    b_.stop();
    std::lock_guard<std::mutex> l(sh->mu);
    if(sh->outcome != RegistOutcome::Success) { r.error = sh->outcome == RegistOutcome::Canceled ? "regist canceled" : "regist failed"; return r; }
    const auto& d = sh->data;
    if(d.rpRegistKey[0] == 0) { r.error = "empty regist key"; return r; }
    if(allZero(d.rpKey, sizeof d.rpKey)) { r.error = "empty morning"; return r; }
    std::memcpy(r.keys.registKey.data(), d.rpRegistKey, 16);
    std::memcpy(r.keys.morning.data(), d.rpKey, 16);
    r.keys.keyType = d.rpKeyType;
    static const char* hx = "0123456789abcdef";
    for(auto b : d.serverMac) { r.keys.mac += hx[b >> 4]; r.keys.mac += hx[b & 15]; }
    r.keys.nickname.assign(d.nickname, strnlen(d.nickname, sizeof d.nickname));
    r.ok = true;
    return r;
}
}
