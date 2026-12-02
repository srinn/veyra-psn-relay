// 단위 시험 실행기: vpr_tests <이름> [--dir 경로]
#include "ProfileWriter.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace vpr;
namespace fs = std::filesystem;
namespace {
VeyraProfile sample() {
    VeyraProfile p; p.host = "127.0.0.1"; p.consoleId = "5c843c3eec75";
    for(int i = 0; i < 8; ++i) p.accountId[i] = std::uint8_t(0x10 + i);
    for(int i = 0; i < 16; ++i) { p.registrationKey[i] = std::uint8_t(0xA0 + i); p.sessionKey[i] = std::uint8_t(0x50 + i); }
    return p;
}
std::string arg(int argc, char** argv, const char* k, const std::string& d) {
    for(int i = 2; i + 1 < argc; ++i) if(std::string(argv[i]) == k) return argv[i + 1];
    return d;
}
}
int main(int argc, char** argv) {
    if(argc < 2) { std::puts("usage: vpr_tests <case> [--dir DIR]"); return 1; }
    std::string c = argv[1];
    fs::path dir = arg(argc, argv, "--dir", (fs::temp_directory_path() / "vpr_profile_test").string());
    std::error_code ec;
    if(c == "profile_roundtrip") {
        fs::remove_all(dir, ec);
        auto p = sample();
        auto w = writeVeyraProfile(p, dir);
        if(!w.ok) { std::printf("error=%s\n", w.error.c_str()); return 2; }
        auto r = readVeyraProfile(w.path);
        bool same = r && r->host == p.host && r->accountId == p.accountId && r->registrationKey == p.registrationKey
                    && r->sessionKey == p.sessionKey && r->consoleId == p.consoleId && r->width == 1920 && r->fps == 60;
        // Veyra 평문 배치: 헤더 28 + 자격 40 + host + viewOnly + len + consoleId
        bool layout = serializeProfile(p).size() == 28 + 40 + 9 + 2 + 12;
        std::printf("roundtrip=%s layout=%s file=%s\n", same ? "ok" : "bad", layout ? "ok" : "bad", w.path.filename().string().c_str());
        return same && layout ? 0 : 2;
    }
    if(c == "profile_keeps_existing") {
        fs::remove_all(dir, ec); fs::create_directories(dir, ec);
        auto existing = dir / "0123456789abcdef0123456789abcdef.dat";
        { std::ofstream f(existing, std::ios::binary); f << "EXISTING-LAN-PROFILE"; }
        auto w = writeVeyraProfile(sample(), dir);
        std::ifstream f(existing, std::ios::binary); std::string s((std::istreambuf_iterator<char>(f)), {});
        bool untouched = w.ok && w.path != existing && s == "EXISTING-LAN-PROFILE";
        std::printf("existing=%s\n", untouched ? "untouched" : "changed");
        return untouched ? 0 : 2;
    }
    if(c == "profile_rejects_bad_host") {
        auto p = sample(); p.host = "bad host!";
        auto w = writeVeyraProfile(p, dir);
        std::printf("rejected=%d\n", w.ok ? 0 : 1);
        return w.ok ? 0 : 2; // 거부되면 실패 종료 → ctest WILL_FAIL
    }
    std::printf("unknown case %s\n", c.c_str());
    return 1;
}
