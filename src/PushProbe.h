#pragma once
// PSN 알림(push) WebSocket 진단: chiaki 와 같은 요청을 몇 가지 변형으로 보내 상태 코드·응답 머리·본문을 기록한다.
// 토큰 값은 기록하지 않는다.
#include <functional>
#include <string>

namespace vpr {
void probePushWebSocket(const std::string& accessToken, const std::function<void(const std::string&)>& log);
}
