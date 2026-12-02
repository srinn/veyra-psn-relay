#include "ProfileWriter.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <random>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#include <shlobj.h>
#pragma comment(lib, "crypt32.lib")
#endif

namespace vpr {
namespace {
void put32(std::string& b, std::uint32_t v) { for(int i = 0; i < 4; ++i) b.push_back(char(v >> (8 * i))); }
std::uint32_t get32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24); }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
// Veyra src/remoteplay/Validation.cpp validHost 와 같은 규칙
bool validHost(const std::string& host) {
    if(host.empty() || host.size() > 253 || host.front() == '.' || host.back() == '.') return false;
    bool numeric = true;
    for(char c : host) { if(!digit(c) && c != '.') numeric = false; if(!(digit(c) || alpha(c) || c == '.' || c == '-')) return false; }
    std::size_t begin = 0, labels = 0;
    while(begin < host.size()) {
        auto end = host.find('.', begin);
        auto label = host.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        if(label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        if(numeric) {
            if(label.size() > 3 || (label.size() > 1 && label.front() == '0')) return false;
            unsigned v = 0; for(char c : label) v = v * 10 + unsigned(c - '0'); if(v > 255) return false;
        }
        ++labels; if(end == std::string::npos) break; begin = end + 1;
    }
    return !numeric || labels == 4;
}
bool hex12(const std::string& s) { return s.size() == 12 && std::all_of(s.begin(), s.end(), [](char c) { return digit(c) || (c >= 'a' && c <= 'f'); }); }
bool hexAny(const std::string& s) { return std::all_of(s.begin(), s.end(), [](char c) { return digit(c) || (c >= 'a' && c <= 'f'); }); }
}

std::filesystem::path veyraProfileDirectory() {
#ifdef _WIN32
    PWSTR raw = nullptr;
    if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw))) {
        std::filesystem::path r(raw); CoTaskMemFree(raw); return r / L"Veyra" / L"remoteplay";
    }
#endif
    return {};
}

std::optional<std::string> validateProfile(const VeyraProfile& p) {
    if(!validHost(p.host)) return "invalid host";
    if(!((p.width == 1280 && p.height == 720) || (p.width == 1920 && p.height == 1080))) return "only 720p/1080p";
    if(p.fps != 30 && p.fps != 60) return "fps must be 30 or 60";
    if(p.bitrateKbps < 1000 || p.bitrateKbps > 100000) return "bitrate 1000..100000";
    if(p.codec > 2) return "codec";
    if(!p.consoleId.empty() && !hex12(p.consoleId)) return "consoleId";
    return std::nullopt;
}

std::string serializeProfile(const VeyraProfile& p) {
    std::string b = {'V', 'R', 'P', char(2)};
    put32(b, std::uint32_t(p.host.size())); put32(b, p.width); put32(b, p.height);
    put32(b, p.fps); put32(b, p.bitrateKbps); put32(b, p.codec);
    b.append(reinterpret_cast<const char*>(p.accountId.data()), 8);
    b.append(reinterpret_cast<const char*>(p.registrationKey.data()), 16);
    b.append(reinterpret_cast<const char*>(p.sessionKey.data()), 16);
    b += p.host;
    b.push_back(p.viewOnly ? 1 : 0);
    b.push_back(char(p.consoleId.size()));
    b += p.consoleId;
    return b;
}

// Veyra loadProfile 과 같은 규칙으로 읽는다(시험에서 왕복 확인용)
std::optional<VeyraProfile> parseProfile(const std::string& s) {
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const std::size_t n = s.size(), header = 28, cred = 40;
    if(n < header + cred || std::memcmp(p, "VRP", 3) != 0 || (p[3] != 1 && p[3] != 2)) return std::nullopt;
    VeyraProfile r;
    const std::uint32_t hostSize = get32(p + 4);
    if(hostSize == 0 || hostSize > 253) return std::nullopt;
    const std::size_t base = header + cred + hostSize;
    if(n < base || (p[3] == 2 && (n < base + 2 || n != base + 2 + p[base + 1]))) return std::nullopt;
    if(p[3] == 1 && n != base) return std::nullopt;
    r.width = get32(p + 8); r.height = get32(p + 12); r.fps = get32(p + 16); r.bitrateKbps = get32(p + 20); r.codec = get32(p + 24);
    std::memcpy(r.accountId.data(), p + header, 8);
    std::memcpy(r.registrationKey.data(), p + header + 8, 16);
    std::memcpy(r.sessionKey.data(), p + header + 24, 16);
    r.host.assign(reinterpret_cast<const char*>(p + header + cred), hostSize);
    if(p[3] == 2) { r.viewOnly = p[base] != 0; r.consoleId.assign(reinterpret_cast<const char*>(p + base + 2), p[base + 1]); if(!hexAny(r.consoleId)) return std::nullopt; }
    if(validateProfile(r)) return std::nullopt;
    return r;
}

ProfileWriteResult writeVeyraProfile(const VeyraProfile& p, const std::filesystem::path& dir, std::string id) {
    ProfileWriteResult out;
    if(auto e = validateProfile(p)) { out.error = *e; return out; }
    if(id.empty()) {
        std::random_device rd; static const char* hx = "0123456789abcdef";
        for(int i = 0; i < 32; ++i) id.push_back(hx[rd() & 15]);
    }
    if(id.size() != 32 || !hexAny(id)) { out.error = "profile id"; return out; }
    std::error_code ec; std::filesystem::create_directories(dir, ec);
    out.path = dir / (id + ".dat");
#ifdef _WIN32
    auto plain = serializeProfile(p);
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(plain.data())}, enc{};
    BOOL ok = CryptProtectData(&in, L"Veyra PS5 pairing", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &enc);
    SecureZeroMemory(plain.data(), plain.size());
    if(!ok) { out.error = "CryptProtectData"; return out; }
    auto tmp = out.path; tmp += L".tmp";
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f.write(reinterpret_cast<const char*>(enc.pbData), enc.cbData); if(!f) { LocalFree(enc.pbData); out.error = "write"; return out; } }
    LocalFree(enc.pbData);
    if(!MoveFileExW(tmp.c_str(), out.path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { out.error = "rename"; return out; }
    out.ok = true;
#else
    out.error = "DPAPI is Windows only";
#endif
    return out;
}

std::optional<VeyraProfile> readVeyraProfile(const std::filesystem::path& file) {
#ifdef _WIN32
    std::ifstream f(file, std::ios::binary | std::ios::ate);
    if(!f) return std::nullopt;
    auto size = f.tellg(); if(size <= 0 || size > 8192) return std::nullopt;
    std::vector<char> enc(static_cast<std::size_t>(size)); f.seekg(0); f.read(enc.data(), size);
    DATA_BLOB in{DWORD(enc.size()), reinterpret_cast<BYTE*>(enc.data())}, plain{};
    if(!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return std::nullopt;
    std::string s(reinterpret_cast<char*>(plain.pbData), plain.cbData);
    SecureZeroMemory(plain.pbData, plain.cbData); LocalFree(plain.pbData);
    return parseProfile(s);
#else
    (void)file; return std::nullopt;
#endif
}
}
