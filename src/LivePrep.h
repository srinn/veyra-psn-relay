#pragma once
// 실제 연결 전에 필요한 것을 채운다: 저장된 토큰(만료가 가까우면 갱신), 계정 ID, 콘솔 duid.
// CLI(vpr serve)와 창 앱이 함께 쓴다. 네트워크를 쓰므로 작업 스레드에서 부른다.
#include "PsnHosts.h"
#include "Serve.h"
#include <filesystem>
#include <string>
#include <vector>

namespace vpr {
// 성공하면 빈 문자열, 실패하면 error= 에 쓸 사유
std::string prepareLiveOptions(ServeOptions& o, const std::filesystem::path& tokenFile);
// 로그인돼 있으면 계정의 콘솔 목록
bool fetchConsoles(const std::filesystem::path& tokenFile, std::vector<PsnHost>& out, std::string& err);
bool haveSavedLogin(const std::filesystem::path& tokenFile);
}
