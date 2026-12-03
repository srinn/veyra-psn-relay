#include "RudpCtrlTransport.h"
#include <chiaki/http.h>
#include <chiaki/log.h>
#include "ChiakiLogSink.h"
#include <chiaki/remote/rudp.h>
#include <chiaki/stoppipe.h>
#include <chrono>
#include <cstring>
#include <vector>

namespace vpr {
namespace {
ChiakiLog* rudpLog() { return vprChiakiLog(); }
int dataOffset(std::uint8_t subtype) { return subtype == 0x12 ? 8 : subtype == 0x26 ? 6 : 2; }
std::uint16_t be16(const std::uint8_t* p) { return std::uint16_t((p[0] << 8) | p[1]); }
std::uint32_t be32(const std::uint8_t* p) { return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3]; }
}

namespace {
bool ieq(const std::string& a, const char* b) {
    std::size_t n = std::strlen(b);
    if(a.size() < n) return false;
    for(std::size_t i = 0; i < n; ++i) { char x = a[i], y = b[i]; if(x >= 'A' && x <= 'Z') x = char(x + 32); if(y >= 'A' && y <= 'Z') y = char(y + 32); if(x != y) return false; }
    return true;
}
std::string lower(std::string s) { for(auto& c : s) if(c >= 'A' && c <= 'Z') c = char(c + 32); return s; }
std::string trim(std::string s) { while(!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(0, 1); while(!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back(); return s; }
}

std::string rewriteSessionHeaders(const std::string& req, const std::string& hostPort, const std::string& keyHex, int* keyMatched) {
    if(keyMatched) *keyMatched = -1;
    auto end = req.find("\r\n\r\n");
    if(end == std::string::npos) return req;
    std::string head = req.substr(0, end + 2), rest = req.substr(end + 2), out;
    std::size_t pos = 0;
    while(pos < head.size()) {
        auto e = head.find("\r\n", pos);
        if(e == std::string::npos) e = head.size();
        std::string line = head.substr(pos, e - pos);
        if(!hostPort.empty() && ieq(line, "host:")) line = "Host: " + hostPort;
        else if(ieq(line, "rp-registkey:")) {
            std::string v = trim(line.substr(13));
            if(keyMatched) *keyMatched = (!keyHex.empty() && lower(v) == lower(keyHex)) ? 1 : 0;
            if(!keyHex.empty()) line = "RP-Registkey: " + keyHex;
        }
        out += line + "\r\n";
        pos = e + 2;
    }
    return out + rest;
}

RudpCtrlTransport::RudpCtrlTransport(rudp_t* r) : r_(r) {
    auto* sp = new ChiakiStopPipe;
    if(chiaki_stop_pipe_init(sp) == CHIAKI_ERR_SUCCESS) stopPipe_ = sp; else delete sp;
}
RudpCtrlTransport::~RudpCtrlTransport() {
    if(stopPipe_) { auto* sp = static_cast<ChiakiStopPipe*>(stopPipe_); chiaki_stop_pipe_fini(sp); delete sp; }
}

void RudpCtrlTransport::pushDown(std::string s) {
    if(s.empty()) return;
    std::lock_guard<std::mutex> l(qMu_); q_.push_back(std::move(s)); qCv_.notify_all();
}

bool RudpCtrlTransport::handshake(std::uint16_t* remoteCounter) {
    if(skipHandshake_) return true;
    RudpMessage m;
    if(chiaki_rudp_send_recv(r_, &m, nullptr, 0, 0, INIT_REQUEST, INIT_RESPONSE, 8, 3) != CHIAKI_ERR_SUCCESS) return false;
    if(m.data_size < 8) { chiaki_rudp_message_pointers_free(&m); return false; }
    std::vector<std::uint8_t> init(m.data + 8, m.data + m.data_size);
    chiaki_rudp_message_pointers_free(&m);
    if(chiaki_rudp_send_recv(r_, &m, init.data(), init.size(), 0, COOKIE_REQUEST, COOKIE_RESPONSE, 2, 3) != CHIAKI_ERR_SUCCESS) return false;
    // chiaki session.c 처럼 COOKIE 응답의 remote_counter 를 다음 SESSION_MESSAGE 의 ack 로 쓴다(0 을 보내면 PS5 가 FINISH 로 끊는다)
    if(remoteCounter) *remoteCounter = m.remote_counter;
    chiaki_rudp_message_pointers_free(&m);
    return true;
}

bool RudpCtrlTransport::httpExchange(const std::uint8_t* d, std::size_t n, bool isCtrl) {
    std::lock_guard<std::mutex> l(rudpMu_);
    if(isCtrl) ctrlOpen_ = false;
    std::uint16_t remote = 0;
    if(!handshake(&remote)) return false;
    std::string raw(reinterpret_cast<const char*>(d), n);
    if(!hostPort_.empty() || !keyHex_.empty()) {
        int km = -1;
        raw = rewriteSessionHeaders(raw, hostPort_, keyHex_, &km);
        CHIAKI_LOGI(rudpLog(), "vpr: %s request host=%s key_match=%d", isCtrl ? "ctrl" : "session", hostPort_.c_str(), km);
    }
    std::vector<char> req(raw.begin(), raw.end());
    char buf[4096]; std::size_t headerSize = 0, received = 0;
    if(chiaki_send_recv_http_header_psn(r_, rudpLog(), &remote, req.data(), req.size(), buf, sizeof buf, &headerSize, &received) != CHIAKI_ERR_SUCCESS)
        return false;
    pushDown(std::string(buf, received));
    if(isCtrl) {
        chiaki_rudp_send_ack_message(r_, remote);
        ctrlOpen_ = true;
    } else {
        RudpMessage m;
        if(chiaki_rudp_send_recv(r_, &m, nullptr, 0, remote, ACK, FINISH, 0, 3) == CHIAKI_ERR_SUCCESS) chiaki_rudp_message_pointers_free(&m);
    }
    return true;
}

bool RudpCtrlTransport::send(CtrlKind k, const std::uint8_t* d, std::size_t n) {
    if(!r_) return false;
    switch(k) {
    case CtrlKind::SessionHttp: return httpExchange(d, n, false);
    case CtrlKind::CtrlHttp:    return httpExchange(d, n, true);
    case CtrlKind::CtrlMsg: {
        if(n == 0 || n > kMaxCtrlMessage) return false;
        std::vector<std::uint8_t> m(d, d + n); // chiaki 는 const 가 아닌 포인터를 받는다
        return chiaki_rudp_send_ctrl_message(r_, m.data(), m.size()) == CHIAKI_ERR_SUCCESS;
    }
    case CtrlKind::SwitchToStream:
        return chiaki_rudp_send_switch_to_stream_connection_message(r_) == CHIAKI_ERR_SUCCESS;
    }
    return false;
}

int RudpCtrlTransport::recv(std::uint8_t* out, std::size_t cap, int timeoutMs) {
    {
        std::unique_lock<std::mutex> l(qMu_);
        if(q_.empty() && !(ctrlOpen_ && r_ && stopPipe_))
            qCv_.wait_for(l, std::chrono::milliseconds(timeoutMs), [&] { return !q_.empty(); });
        if(!q_.empty()) {
            auto s = std::move(q_.front()); q_.pop_front();
            std::size_t k = std::min(cap, s.size()); std::memcpy(out, s.data(), k);
            if(k < s.size()) q_.push_front(s.substr(k));
            return int(k);
        }
    }
    if(!(ctrlOpen_ && r_ && stopPipe_)) return 0;
    std::unique_lock<std::mutex> rl(rudpMu_, std::try_to_lock);
    if(!rl.owns_lock()) return 0; // HTTP 교환 중
    auto err = chiaki_rudp_stop_pipe_select_single(r_, static_cast<ChiakiStopPipe*>(stopPipe_), std::uint64_t(timeoutMs));
    if(err == CHIAKI_ERR_TIMEOUT) return 0;
    if(err != CHIAKI_ERR_SUCCESS) return -1;
    RudpMessage msg;
    if(chiaki_rudp_recv_only(r_, 1500, &msg) != CHIAKI_ERR_SUCCESS) return -1;
    std::string got; bool finished = false;
    std::uint16_t remote = msg.remote_counter;
    // ctrl.c 의 수신 규칙을 따른다(subtype 별 ack·데이터 위치, 하위 메시지 사슬)
    for(RudpMessage* cur = &msg; cur; cur = cur->subMessage) {
        if(!cur->data || cur->data_size < 4) continue;
        std::uint8_t st = cur->subtype;
        if(st == 0x12 || st == 0x26 || st == 0x36 || st == 0x24) chiaki_rudp_ack_packet(r_, be16(cur->data + 2));
        if(st == 0x24) continue;
        if(st == 0xC0) { finished = true; continue; }
        chiaki_rudp_send_ack_message(r_, remote);
        int off = (st == 0x12 || st == 0x26 || st == 0x36 || st == 0x02) ? dataOffset(st) : 4;
        if(cur->data_size < std::size_t(off) + 8) continue;
        std::uint32_t plen = be32(cur->data + off);
        if(cur->data_size - off - 8 == plen) got.append(reinterpret_cast<const char*>(cur->data + off), cur->data_size - off);
    }
    chiaki_rudp_message_pointers_free(&msg); // 하위 메시지 사슬까지 푼다
    if(finished && got.empty()) return -1;
    if(got.empty()) return 0;
    std::size_t k = std::min(cap, got.size()); std::memcpy(out, got.data(), k);
    if(k < got.size()) pushDown(got.substr(k));
    return int(k);
}
}
