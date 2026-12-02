#include "AppSettings.h"
#include <json-c/json.h>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace vpr {
std::filesystem::path AppSettings::defaultPath() {
    const char* la = std::getenv("LOCALAPPDATA");
    std::filesystem::path base = la ? std::filesystem::path(la) : std::filesystem::temp_directory_path();
    return base / "veyra-psn-relay" / "settings.json";
}

bool AppSettings::save(const std::filesystem::path& file) const {
    for(char c : duid) if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    json_object* o = json_object_new_object();
    json_object_object_add(o, "duid", json_object_new_string(duid.c_str()));
    json_object_object_add(o, "runAtLogin", json_object_new_boolean(runAtLogin));
    json_object_object_add(o, "autoStart", json_object_new_boolean(autoStart));
    std::string text = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PRETTY);
    json_object_put(o);
    std::error_code ec; std::filesystem::create_directories(file.parent_path(), ec);
    auto tmp = file; tmp += ".tmp";
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f << text << '\n'; if(!f) return false; }
    std::filesystem::rename(tmp, file, ec);
    return !ec;
}

AppSettings AppSettings::load(const std::filesystem::path& file) {
    AppSettings s;
    std::ifstream f(file, std::ios::binary);
    if(!f) return s;
    std::string text((std::istreambuf_iterator<char>(f)), {});
    if(text.size() > 65536) return s;
    json_object* o = json_tokener_parse(text.c_str());
    if(!o || !json_object_is_type(o, json_type_object)) { if(o) json_object_put(o); return s; }
    json_object* v = nullptr;
    if(json_object_object_get_ex(o, "duid", &v) && json_object_is_type(v, json_type_string)) {
        std::string d = json_object_get_string(v);
        bool hex = true; for(char c : d) if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) hex = false;
        if(hex) s.duid = d;
    }
    if(json_object_object_get_ex(o, "runAtLogin", &v) && json_object_is_type(v, json_type_boolean)) s.runAtLogin = json_object_get_boolean(v) != 0;
    if(json_object_object_get_ex(o, "autoStart", &v) && json_object_is_type(v, json_type_boolean)) s.autoStart = json_object_get_boolean(v) != 0;
    json_object_put(o);
    return s;
}
}
