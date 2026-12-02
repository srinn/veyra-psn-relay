#include "TokenStore.h"
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#pragma comment(lib, "crypt32.lib")
#endif

namespace vpr {
namespace {
constexpr const char* kMagic = "VPRT1";
bool hasNewline(const std::string& s) { return s.find('\n') != std::string::npos || s.find('\r') != std::string::npos; }
}

std::filesystem::path TokenStore::defaultPath() {
    const char* la = std::getenv("LOCALAPPDATA");
    std::filesystem::path base = la ? std::filesystem::path(la) : std::filesystem::temp_directory_path();
    return base / "veyra-psn-relay" / "tokens.dat";
}

TokenStoreResult TokenStore::save(const PsnTokens& t) const {
    TokenStoreResult r;
    if(t.access.empty()) { r.error = "empty access token"; return r; }
    if(hasNewline(t.access) || hasNewline(t.refresh)) { r.error = "bad token"; return r; }
    std::string plain = std::string(kMagic) + "\n" + t.access + "\n" + t.refresh + "\n" + std::to_string(t.expiresAt) + "\n";
#ifdef _WIN32
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(plain.data())}, enc{};
    BOOL ok = CryptProtectData(&in, L"veyra-psn-relay tokens", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &enc);
    SecureZeroMemory(plain.data(), plain.size());
    if(!ok) { r.error = "CryptProtectData"; return r; }
    std::error_code ec; std::filesystem::create_directories(file_.parent_path(), ec);
    auto tmp = file_; tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(enc.pbData), enc.cbData);
        if(!f) { LocalFree(enc.pbData); r.error = "write"; return r; }
    }
    LocalFree(enc.pbData);
    if(!MoveFileExW(tmp.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { r.error = "rename"; return r; }
    r.ok = true;
#else
    r.error = "DPAPI is Windows only";
#endif
    return r;
}

std::optional<PsnTokens> TokenStore::load(std::string* error) const {
    auto bad = [&](const char* e) -> std::optional<PsnTokens> { if(error) *error = e; return std::nullopt; };
    std::ifstream f(file_, std::ios::binary);
    if(!f) return bad("no token file");
    std::vector<char> data((std::istreambuf_iterator<char>(f)), {});
    if(data.empty() || data.size() > 65536) return bad("bad token file");
#ifdef _WIN32
    DATA_BLOB in{DWORD(data.size()), reinterpret_cast<BYTE*>(data.data())}, out{};
    if(!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return bad("CryptUnprotectData");
    std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    std::istringstream ss(plain);
    std::string magic, exp; PsnTokens t;
    bool ok = std::getline(ss, magic) && magic == kMagic && std::getline(ss, t.access) && std::getline(ss, t.refresh) && std::getline(ss, exp);
    SecureZeroMemory(plain.data(), plain.size());
    if(!ok || t.access.empty() || exp.empty()) return bad("bad token file");
    for(char c : exp) if((c < '0' || c > '9') && c != '-') return bad("bad token file");
    t.expiresAt = std::stoll(exp);
    return t;
#else
    return bad("DPAPI is Windows only");
#endif
}
}
