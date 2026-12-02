#pragma once
#include "Http.h"
#include <string>
#include <vector>
namespace vpr {
struct PsnHost { std::string name; std::string duid; bool remotePlay = false; };
struct HostsResult { bool ok = false; std::string error; std::vector<PsnHost> hosts; };
// 계정에 묶인 PS5 목록(cloudAssistedNavigation)
HostsResult listHosts(HttpClient& http, const std::string& accessToken);
}
