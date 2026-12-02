#pragma once
// PSN 토큰을 DPAPI(현재 사용자)로 암호화해 파일에 둔다. 원문은 화면·로그에 쓰지 않는다.
#include "PsnAuth.h"
#include <filesystem>
#include <optional>
#include <string>

namespace vpr {
struct TokenStoreResult { bool ok = false; std::string error; };
class TokenStore {
public:
    explicit TokenStore(std::filesystem::path file) : file_(std::move(file)) {}
    // %LOCALAPPDATA%\veyra-psn-relay\tokens.dat
    static std::filesystem::path defaultPath();
    TokenStoreResult save(const PsnTokens& t) const;
    std::optional<PsnTokens> load(std::string* error = nullptr) const;
    const std::filesystem::path& path() const { return file_; }
private:
    std::filesystem::path file_;
};
}
