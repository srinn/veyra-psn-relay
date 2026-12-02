#include "Json.h"
#include <json-c/json.h>
namespace vpr {
JsonDoc::JsonDoc(const std::string& text) {
    json_tokener* tok = json_tokener_new();
    if(!tok) return;
    root_ = json_tokener_parse_ex(tok, text.c_str(), int(text.size()));
    if(json_tokener_get_error(tok) != json_tokener_success && root_) { json_object_put(root_); root_ = nullptr; }
    json_tokener_free(tok);
}
JsonDoc::~JsonDoc() { if(root_) json_object_put(root_); }
std::optional<std::string> jsonString(json_object* o, const char* k) {
    json_object* v = nullptr;
    if(!o || !json_object_object_get_ex(o, k, &v) || !json_object_is_type(v, json_type_string)) return std::nullopt;
    return std::string(json_object_get_string(v));
}
std::optional<long long> jsonInt(json_object* o, const char* k) {
    json_object* v = nullptr;
    if(!o || !json_object_object_get_ex(o, k, &v) || !json_object_is_type(v, json_type_int)) return std::nullopt;
    return json_object_get_int64(v);
}
}
