#include "RudpCtrlTransport.h"
#include <chiaki/http.h>
#include <chiaki/log.h>
#include "ChiakiLogSink.h"
#include <chiaki/remote/rudp.h>
#include <chiaki/rpcrypt.h>
#include <chiaki/base64.h>
#include <chiaki/common.h>
#include <chiaki/stoppipe.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <cstdlib>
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

namespace {
// 진단: rpcrypt 로 풀어 본 앞 8바이트(키·카운터 검증용, 비밀값이 아니다 — ctrl 메시지 평문)
std::string plainHex(void* rp, std::uint64_t ctr, const std::uint8_t* p, std::size_t n) {
    if(!rp || !p || n == 0) return "-";
    std::size_t k = n < 8 ? n : 8;
    std::vector<std::uint8_t> tmp(p, p + n), out(n);
    if(chiaki_rpcrypt_decrypt(static_cast<ChiakiRPCrypt*>(rp), ctr, tmp.data(), out.data(), n) != CHIAKI_ERR_SUCCESS) return "err";
    std::string r; char b[4];
    for(std::size_t i = 0; i < k; ++i) { std::snprintf(b, sizeof b, "%02x", out[i]); r += b; }
    return r;
}
}

std::string RudpCtrlTransport::decodeLaunchSpec(const std::uint8_t* p, std::size_t n) const {
    if(!rpcrypt_ || !p) return "";
    auto isB64 = [](std::uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '='; };
    std::size_t bestAt = 0, bestLen = 0;
    for(std::size_t i = 0; i < n;) {
        std::size_t j = i; while(j < n && isB64(p[j])) ++j;
        if(j - i > bestLen) { bestLen = j - i; bestAt = i; }
        i = j + 1;
    }
    if(bestLen < 64) return "";
    bestLen &= ~std::size_t(3);
    std::vector<std::uint8_t> raw(bestLen);
    std::size_t rawLen = raw.size();
    if(chiaki_base64_decode(reinterpret_cast<const char*>(p + bestAt), bestLen, raw.data(), &rawLen) != CHIAKI_ERR_SUCCESS) return "b64err";
    std::vector<std::uint8_t> ks(rawLen, 0);
    if(chiaki_rpcrypt_encrypt(static_cast<ChiakiRPCrypt*>(rpcrypt_), 0, ks.data(), ks.data(), rawLen) != CHIAKI_ERR_SUCCESS) return "crypterr";
    std::string out;
    for(std::size_t i = 0; i < rawLen; ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i] ^ ks[i]);
        if(c == 0) break;
        out.push_back(c >= 32 && c < 127 ? char(c) : '.');
    }
    return out;
}

bool recryptCtrlMessage(void* rpcrypt, std::uint64_t counter, std::uint8_t* msg, std::size_t n) {
    return recryptCtrlMessageTo(rpcrypt, counter, counter + 1, msg, n);
}
bool recryptCtrlMessageTo(void* rpcrypt, std::uint64_t counter, std::uint64_t to, std::uint8_t* msg, std::size_t n) {
    if(!rpcrypt || !msg || n < 8) return false;
    std::uint32_t plen = (std::uint32_t(msg[0]) << 24) | (std::uint32_t(msg[1]) << 16) | (std::uint32_t(msg[2]) << 8) | msg[3];
    if(plen == 0 || std::size_t(plen) + 8 > n) return false;
    auto* rp = static_cast<ChiakiRPCrypt*>(rpcrypt);
    std::vector<std::uint8_t> plain(plen);
    if(chiaki_rpcrypt_decrypt(rp, counter, msg + 8, plain.data(), plen) != CHIAKI_ERR_SUCCESS) return false;
    return chiaki_rpcrypt_encrypt(rp, to, plain.data(), msg + 8, plen) == CHIAKI_ERR_SUCCESS;
}

int countEncryptedCtrlHeaders(const std::string& req) {
    static const char* names[] = {"\r\nrp-auth:", "\r\nrp-did:", "\r\nrp-ostype:", "\r\nrp-startbitrate:", "\r\nrp-streamingtype:"};
    std::string low = req; for(auto& ch : low) if(ch >= 'A' && ch <= 'Z') ch = char(ch + 32);
    int n = 0; for(auto* nm : names) if(low.find(nm) != std::string::npos) ++n;
    return n;
}

bool parseRpNonce(const std::string& resp, std::uint8_t out[16]) {
    std::string low = resp; for(auto& ch : low) if(ch >= 'A' && ch <= 'Z') ch = char(ch + 32);
    auto p = low.find("\r\nrp-nonce:");
    if(p == std::string::npos) return false;
    p += 11;
    auto e = resp.find("\r\n", p);
    std::string v = resp.substr(p, e == std::string::npos ? std::string::npos : e - p);
    while(!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
    while(!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
    std::uint8_t buf[64]; std::size_t sz = sizeof buf;
    if(chiaki_base64_decode(v.c_str(), v.size(), buf, &sz) != CHIAKI_ERR_SUCCESS || sz != 16) return false;
    std::memcpy(out, buf, 16);
    return true;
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
    delete static_cast<ChiakiRPCrypt*>(rpcrypt_); rpcrypt_ = nullptr;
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
    int encHeaders = isCtrl ? countEncryptedCtrlHeaders(raw) : 0;
    char buf[4096]; std::size_t headerSize = 0, received = 0;
    if(chiaki_send_recv_http_header_psn(r_, rudpLog(), &remote, req.data(), req.size(), buf, sizeof buf, &headerSize, &received) != CHIAKI_ERR_SUCCESS)
        return false;
    pushDown(std::string(buf, received));
    if(!isCtrl) {
        std::uint8_t nn[16];
        if(parseRpNonce(std::string(buf, received), nn)) { std::memcpy(nonce_.data(), nn, 16); haveNonce_ = true; }
    }
    if(isCtrl && haveNonce_ && haveMorning_ && std::string(buf, received).find(" 200 ") != std::string::npos) {
        if(!rpcrypt_) rpcrypt_ = new ChiakiRPCrypt;
        chiaki_rpcrypt_init_auth(static_cast<ChiakiRPCrypt*>(rpcrypt_), CHIAKI_TARGET_PS5_1, nonce_.data(), morning_.data());
        veyraCounter_ = std::uint64_t(encHeaders); cryptReady_ = true; recryptLogged_ = 0; droppedCtrl_ = 0;
        {
            // 실험: Veyra 만 보내는 ctrl 0x11 을 PS5 로 넘기지 않는다(원본 chiaki 는 보내지 않는다).
            // drop_ctrl.txt(실행 폴더)에 16진 종류를 적으면 그것으로 바꾼다. 'none' 이면 끈다.
            dropTypes_.clear(); // 0x11 은 원인이 아니었다(16차) — 기본은 모두 넘긴다
            if(FILE* f = std::fopen("drop_ctrl.txt", "r")) {
                char line[256] = {0}; std::size_t got = std::fread(line, 1, sizeof line - 1, f); std::fclose(f); line[got] = 0;
                dropTypes_.clear();
                if(!std::strstr(line, "none")) { char* q = line; while(*q) { char* e = nullptr; unsigned long v = std::strtoul(q, &e, 16); if(e == q) { ++q; continue; } dropTypes_.push_back(unsigned(v)); q = e; } }
            }
            std::string dl; char tb[16]; for(unsigned t : dropTypes_) { std::snprintf(tb, sizeof tb, "0x%x ", t); dl += tb; }
            CHIAKI_LOGI(rudpLog(), "vpr: ctrl drop types=%s", dl.empty() ? "none" : dl.c_str());
        }
        remoteCounter_ = std::string(buf, received).find("RP-Server-Type") != std::string::npos ? 1 : 0; remoteLogged_ = 0;
        CHIAKI_LOGI(rudpLog(), "vpr: ctrl crypt fix ready start_counter=%d", encHeaders);
    } else if(isCtrl) {
        CHIAKI_LOGW(rudpLog(), "vpr: ctrl crypt fix NOT ready nonce=%d morning=%d", haveNonce_ ? 1 : 0, haveMorning_ ? 1 : 0);
    }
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
        if(cryptReady_ && n >= 8) {
            std::uint32_t plen = (std::uint32_t(m[0]) << 24) | (std::uint32_t(m[1]) << 16) | (std::uint32_t(m[2]) << 8) | m[3];
            std::uint16_t type = std::uint16_t((m[4] << 8) | m[5]);
            if(plen > 0) {
                // LOGIN_PIN_REP(0x8004)는 원본도 PSN 에서 LAN 과 같은 카운터를 쓴다
                std::string plainVeyra = plainHex(rpcrypt_, veyraCounter_, m.data() + 8, plen);
                bool drop = false; for(unsigned t : dropTypes_) if(t == type) drop = true;
                if(drop) {
                    CHIAKI_LOGI(rudpLog(), "vpr: ctrl drop veyra type=0x%x len=%u at=%llu plain=%s", unsigned(type), unsigned(plen), (unsigned long long)veyraCounter_, plainVeyra.c_str());
                    ++veyraCounter_; ++droppedCtrl_;
                    return true;
                }
                std::uint64_t outCtr = veyraCounter_ + (type == 0x8004 ? 0 : 1) - droppedCtrl_;
                bool ok = outCtr == veyraCounter_ ? true : recryptCtrlMessageTo(rpcrypt_, veyraCounter_, outCtr, m.data(), m.size());
                if(recryptLogged_ < 12) CHIAKI_LOGI(rudpLog(), "vpr: veyra ctrl type=0x%x plain_at_%llu=%s", unsigned(type), (unsigned long long)veyraCounter_, plainVeyra.c_str());
                if(recryptLogged_ < 12) { ++recryptLogged_; CHIAKI_LOGI(rudpLog(), "vpr: ctrl recrypt type=0x%x len=%u counter=%llu->%llu ok=%d plain_now=%s", unsigned(type), unsigned(plen), (unsigned long long)veyraCounter_, (unsigned long long)outCtr, ok ? 1 : 0, plainHex(rpcrypt_, outCtr, m.data() + 8, plen).c_str()); }
                ++veyraCounter_;
            }
        }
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
        if(cur->data_size - off - 8 == plen && be16(cur->data + off + 4) == 0x34) {
            CHIAKI_LOGI(rudpLog(), "vpr: ps5 switch-to-stream ack (ctrl 0x34)");
            std::function<void()> f; { std::lock_guard<std::mutex> l(hookMu_); f = onSwitchAck_; }
            if(f) f();
        }
        if(cryptReady_ && plen > 0 && cur->data_size - off - 8 == plen) {
            std::uint16_t ty = be16(cur->data + off + 4);
            if(remoteLogged_ < 12) { ++remoteLogged_; CHIAKI_LOGI(rudpLog(), "vpr: ps5 ctrl type=0x%x len=%u counter=%llu plain=%s", unsigned(ty), unsigned(plen), (unsigned long long)remoteCounter_, plainHex(rpcrypt_, remoteCounter_, cur->data + off + 8, plen).c_str()); }
            ++remoteCounter_;
        }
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
