#include "PsnHosts.h"
#include "Json.h"
#include <json-c/json.h>

namespace vpr {
HostsResult listHosts(HttpClient& http, const std::string& access) {
    HostsResult out;
    if(access.empty()) { out.error = "no access token"; return out; }
    auto r = http.get("https://web.np.playstation.com/api/cloudAssistedNavigation/v2/users/me/clients?platform=PS5&includeFields=device&limit=10&offset=0",
                      {{"Authorization", "Bearer " + access}, {"Content-Type", "application/json; charset=utf-8"}});
    if(!r.error.empty()) { out.error = "network: " + r.error; return out; }
    if(r.status != 200) { out.error = "http " + std::to_string(r.status); return out; }
    JsonDoc doc(r.body);
    json_object* clients = nullptr;
    if(!doc.ok() || !json_object_object_get_ex(doc.root(), "clients", &clients) || !json_object_is_type(clients, json_type_array)) { out.error = "json clients"; return out; }
    for(std::size_t i = 0, n = json_object_array_length(clients); i < n; ++i) {
        json_object* c = json_object_array_get_idx(clients, i);
        json_object* dev = nullptr;
        auto duid = jsonString(c, "duid");
        if(!duid || !json_object_object_get_ex(c, "device", &dev)) continue;
        PsnHost h; h.duid = *duid; h.name = jsonString(dev, "name").value_or("");
        json_object* feats = nullptr;
        if(json_object_object_get_ex(dev, "enabledFeatures", &feats) && json_object_is_type(feats, json_type_array))
            for(std::size_t k = 0; k < json_object_array_length(feats); ++k) {
                json_object* f = json_object_array_get_idx(feats, k);
                if(json_object_is_type(f, json_type_string) && std::string(json_object_get_string(f)) == "remotePlay") h.remotePlay = true;
            }
        out.hosts.push_back(std::move(h));
    }
    out.ok = true;
    return out;
}
}
