#include "PsnAccount.h"
#include "Base64.h"
#include "Json.h"
#include "PsnAuth.h"
#include <cerrno>
#include <cstdlib>

namespace vpr {
AccountResult fetchAccountId(HttpClient& http, const std::string& access) {
    AccountResult out;
    if(access.empty()) { out.error = "no access token"; return out; }
    std::string raw = std::string(VPR_CLIENT_ID) + ":" + VPR_CLIENT_SECRET;
    Headers h{{"Authorization", "Basic " + base64Encode(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size())}, {"Content-Type", "application/json"}};
    auto r = http.get(std::string(kTokenUrl) + "/" + access, h);
    if(!r.error.empty()) { out.error = "network: " + r.error; return out; }
    if(r.status != 200) { out.error = "http " + std::to_string(r.status); return out; }
    JsonDoc doc(r.body);
    if(!doc.ok()) { out.error = "json"; return out; }
    auto uid = jsonString(doc.root(), "user_id");
    if(!uid || uid->empty() || uid->size() > 20) { out.error = "user_id"; return out; }
    for(char c : *uid) if(c < '0' || c > '9') { out.error = "user_id not numeric"; return out; }
    errno = 0;
    char* end = nullptr;
    unsigned long long v = std::strtoull(uid->c_str(), &end, 10);
    if(errno == ERANGE || !end || *end) { out.error = "user_id range"; return out; }
    out.ok = true; out.accountId = v; out.accountIdBase64 = accountIdToBase64(v);
    return out;
}
}
