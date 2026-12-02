#pragma once
#include "Http.h"
#include <string>
namespace vpr {
struct AccountResult { bool ok = false; std::string error; std::string accountIdBase64; unsigned long long accountId = 0; };
// 액세스 토큰으로 PSN 계정 ID 를 조회해 Base64(12자)로 돌려준다
AccountResult fetchAccountId(HttpClient& http, const std::string& accessToken);
}
