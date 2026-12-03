#include "ServeStatus.h"

namespace vpr {
namespace {
bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }
std::string valueOf(const std::string& line, const char* key) {
    auto p = line.find(key);
    if(p == std::string::npos) return {};
    p += std::string(key).size();
    auto e = line.find(' ', p);
    return line.substr(p, e == std::string::npos ? std::string::npos : e - p);
}
std::string linkHint(const std::string& stage) {
    if(stage == "create") return "PSN 세션을 만들지 못했습니다. [PSN 로그인]으로 다시 로그인해 보세요.";
    if(stage == "upnp") return "이 PC 쪽 공유기에서 UPnP를 쓸 수 없습니다. 다른 네트워크에서 다시 시도하거나 공유기 UPnP를 켜 주세요.";
    if(stage == "start") return "PS5가 응답하지 않습니다. PS5가 켜져 있거나 절전 모드의 '인터넷 연결 유지'가 켜져 있는지 확인하세요.";
    if(stage == "punch") return "홀펀칭에 실패했습니다. 네트워크(NAT) 조합 문제일 수 있습니다. 집 공유기 UPnP를 켜거나 다른 네트워크에서 다시 시도하세요.";
    if(stage == "rudp") return "PS5와 제어 통로를 만들지 못했습니다. 다시 시도해 주세요.";
    return "PS5와 통로를 열지 못했습니다(" + stage + ").";
}
std::string errorHint(const std::string& msg) {
    if(starts(msg, "no access token") || starts(msg, "token")) return "PSN 로그인이 필요합니다. [PSN 로그인]을 눌러 주세요.";
    if(starts(msg, "psn push rejected")) return "PSN 알림 서버가 접속을 거부했습니다(403). [PSN 다시 로그인]을 한 뒤 다시 켜 보세요.";
    if(starts(msg, "port busy")) return "다른 프로그램이 중계 포트를 쓰고 있습니다(" + msg.substr(10) + "). chiaki 계열 프로그램이나 다른 중계를 끄세요.";
    if(starts(msg, "regist timeout")) return "PS5가 등록에 답하지 않았습니다. PS5의 '리모트 플레이 사용'이 켜져 있는지 확인하세요.";
    if(starts(msg, "regist")) return "PS5 등록에 실패했습니다(" + msg + ").";
    if(starts(msg, "no console")) return "PSN 계정에 등록된 PS5가 없습니다.";
    if(starts(msg, "account") || starts(msg, "hosts")) return "PSN 계정 정보를 받지 못했습니다. 인터넷 연결과 로그인을 확인하세요.";
    if(starts(msg, "data")) return "영상 통로를 열지 못했습니다(" + msg + "). 다시 시도해 주세요.";
    return "오류: " + msg;
}
}

const char* relayStateName(RelayState s) {
    switch(s) {
    case RelayState::Off: return "off";
    case RelayState::Connecting: return "connecting";
    case RelayState::Registering: return "registering";
    case RelayState::Ready: return "ready";
    case RelayState::Streaming: return "streaming";
    case RelayState::Error: return "error";
    }
    return "?";
}

bool ServeStatus::set(RelayState s, const std::string& head, const std::string& detail) {
    if(v_.state == s && v_.headline == head && v_.detail == detail) return false;
    v_.state = s; v_.headline = head; v_.detail = detail;
    return true;
}

bool ServeStatus::feed(const std::string& raw) {
    std::string line = raw;
    while(!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    if(line.empty()) return false;
    if(starts(line, "serve=standby")) {
        std::string d = "Veyra에서 PS5(127.0.0.1)를 깨우거나 연결하면 자동으로 PSN 통로를 엽니다. Veyra 목록에 PS5가 없거나 미리 열어 두려면 [지금 연결 준비].";
        if(v_.state == RelayState::Error) d = "지난 연결: " + v_.headline + " — " + v_.detail + "\n" + d;
        return set(RelayState::Ready, "대기 중", d);
    }
    if(starts(line, "serve=wake")) return set(RelayState::Connecting, "연결하는 중", "Veyra 요청을 받아 PS5와 PSN 통로를 여는 중입니다(10~20초).");
    if(starts(line, "serve=user_end")) return set(RelayState::Ready, "세션 끊음", "세션을 닫고 대기로 돌아갑니다.");
    if(starts(line, "serve=veyra_gone")) return set(RelayState::Ready, "Veyra 연결 끊김", "세션을 닫고 대기로 돌아갑니다.");
    if(starts(line, "serve=no_client")) return set(RelayState::Ready, "Veyra가 붙지 않음", "통로를 열었지만 2분 동안 Veyra가 연결하지 않아 닫고 대기로 돌아갑니다.");
    if(starts(line, "serve=start")) return set(RelayState::Connecting, "연결하는 중", "PSN 홀펀칭으로 PS5와 통로를 여는 중입니다.");
    if(starts(line, "link=step")) {
        std::string step = valueOf(line + " ", "link=step ");
        if(step == "upnp") return set(RelayState::Connecting, "연결하는 중", "공유기(UPnP)를 확인하는 중입니다.");
        if(step == "create") return set(RelayState::Connecting, "연결하는 중", "PSN에 연결 세션을 만드는 중입니다.");
        if(step == "start") return set(RelayState::Connecting, "연결하는 중", "PS5에 연결을 요청하는 중입니다. PS5가 절전 중이면 깨어나는 데 시간이 걸립니다.");
        if(step == "punch") return set(RelayState::Connecting, "연결하는 중", "홀펀칭으로 PS5와 통로를 뚫는 중입니다.");
        return false;
    }
    if(starts(line, "link=open")) return set(RelayState::Registering, "등록하는 중", "통로가 열렸습니다. PS5에 이번 연결을 등록하는 중입니다.");
    if(starts(line, "link=failed")) return set(RelayState::Error, "연결 실패", linkHint(valueOf(line, "stage=")));
    if(starts(line, "regist=ok")) return set(RelayState::Registering, "등록하는 중", "키를 받았습니다. Veyra 프로필을 준비하는 중입니다.");
    if(starts(line, "serve=ready")) return set(RelayState::Ready, "연결 준비 완료", "Veyra를 열고 호스트 127.0.0.1 로 연결하세요.");
    if(starts(line, "data=open")) {
        if(v_.state == RelayState::Streaming) return false;
        return set(RelayState::Ready, "Veyra 연결됨", "Veyra가 붙었습니다. 영상이 시작되기를 기다리는 중입니다.");
    }
    if(starts(line, "stream=stalled")) {
        if(v_.state == RelayState::Streaming) return false;
        return set(RelayState::Error, "영상이 오지 않음", "Veyra는 붙었지만 PS5가 영상을 보내지 않습니다. Veyra 연결을 끊고 [중계 끄기]→[중계 켜기] 뒤 다시 연결하세요. 계속되면 PS5를 재시작하세요.");
    }
    if(starts(line, "stream=running")) return set(RelayState::Streaming, "스트리밍 중", "PS5 화면이 Veyra로 전달되고 있습니다.");
    if(starts(line, "error=")) {
        std::string msg = line.substr(6);
        // link=failed 가 먼저 왔으면 그 안내를 지킨다
        if(v_.state == RelayState::Error && v_.headline == "연결 실패" && !starts(msg, "psn push")) return false;
        return set(RelayState::Error, "오류", errorHint(msg));
    }
    if(starts(line, "serve=stopped")) {
        if(v_.state == RelayState::Error) return false; // 오류 안내를 남긴다
        return set(RelayState::Off, StatusView{}.headline, StatusView{}.detail);
    }
    return false; // stats·profile 등 화면 상태와 무관한 줄
}
}
