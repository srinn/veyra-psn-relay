#pragma once
// chiaki 라이브러리 로그를 한곳에 모은다. 창 앱(GUI)에서는 표준출력이 없어 버려지므로 serve 로그로 넘긴다.
#include <functional>
#include <string>
#include <chiaki/log.h>

namespace vpr {
ChiakiLog* vprChiakiLog();
// 비우면(빈 함수) 표준출력으로. 토큰처럼 보이는 줄은 가린다
void setChiakiLogSink(std::function<void(const std::string&)> sink);
}
