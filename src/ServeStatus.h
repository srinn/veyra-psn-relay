#pragma once
// serve 로그 줄(link=open, serve=ready, error=… 등)을 창에 보일 상태와 한국어 안내문으로 바꾼다.
#include <string>

namespace vpr {
enum class RelayState { Off, Connecting, Registering, Ready, Streaming, Error };
struct StatusView {
    RelayState state = RelayState::Off;
    std::string headline = "꺼짐";
    std::string detail = "[중계 켜기]를 누르면 PS5와 통로를 엽니다.";
};
const char* relayStateName(RelayState s);

class ServeStatus {
public:
    // 줄 하나를 먹인다. 화면에 보일 것이 바뀌면 true
    bool feed(const std::string& line);
    const StatusView& view() const { return v_; }
    void reset() { v_ = StatusView{}; }
private:
    bool set(RelayState s, const std::string& head, const std::string& detail);
    StatusView v_;
};
}
