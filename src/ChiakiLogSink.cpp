#include "ChiakiLogSink.h"
#include <chiaki/log.h>
#include <cctype>
#include <cstdio>
#include <mutex>

namespace vpr {
namespace {
std::mutex g_mu;
std::function<void(const std::string&)> g_sink;
const char* levelName(ChiakiLogLevel l) {
    switch(l) {
    case CHIAKI_LOG_ERROR: return "E";
    case CHIAKI_LOG_WARNING: return "W";
    case CHIAKI_LOG_INFO: return "I";
    case CHIAKI_LOG_VERBOSE: return "V";
    default: return "D";
    }
}
std::string redact(std::string s) {
    std::string low(s); for(auto& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    for(const char* k : {"token", "authorization", "bearer", "password", "cookie"})
        if(low.find(k) != std::string::npos) return "[민감한 값이 들어 있을 수 있어 가렸습니다]";
    if(s.size() > 600) s = s.substr(0, 600) + "…";
    for(auto& c : s) { unsigned char u = static_cast<unsigned char>(c); if(c == '\n' || c == '\r') c = ' '; else if(u < 0x20 || u >= 0x80) c = '?'; } // chiaki 로그는 ASCII — 깨진 바이트가 UTF-8 판정을 망치지 않게
    return s;
}
void cb(ChiakiLogLevel level, const char* msg, void*) {
    std::string line = std::string(levelName(level)) + " " + redact(msg ? msg : "");
    std::lock_guard<std::mutex> l(g_mu);
    if(g_sink) g_sink(line);
    else { std::printf("chiaki %s\n", line.c_str()); std::fflush(stdout); }
}
}

ChiakiLog* vprChiakiLog() {
    static ChiakiLog log;
    static bool init = (chiaki_log_init(&log, CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO | CHIAKI_LOG_VERBOSE, cb, nullptr), true);
    (void)init;
    return &log;
}
void setChiakiLogSink(std::function<void(const std::string&)> sink) {
    std::lock_guard<std::mutex> l(g_mu);
    g_sink = std::move(sink);
}
}
