#pragma once
#include <optional>
#include <string>
struct json_object;
namespace vpr {
// json-c 를 감싼 얇은 도우미. 소유권은 JsonDoc 이 갖는다.
class JsonDoc {
public:
    explicit JsonDoc(const std::string& text);
    ~JsonDoc();
    JsonDoc(const JsonDoc&) = delete; JsonDoc& operator=(const JsonDoc&) = delete;
    bool ok() const { return root_ != nullptr; }
    json_object* root() const { return root_; }
private:
    json_object* root_ = nullptr;
};
std::optional<std::string> jsonString(json_object* obj, const char* key);
std::optional<long long> jsonInt(json_object* obj, const char* key);
}
