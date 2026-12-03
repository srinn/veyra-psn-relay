#pragma once
// vpr serve: 링크 열기 → PSN 재등록 → Veyra 프로필 → ctrl·데이터 중계·탐색 흉내를 한 번에 띄운다.
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace vpr {
struct ServeOptions {
    bool dryRun = false;
    // 자동 모드: 대기(PS5 휴식처럼 보임) → Veyra 깨우기·접속이 오면 통로를 열고, Veyra 가 끊으면 이 세션을 끝낸다
    bool autoWait = false;
    std::atomic<bool>* wakeNow = nullptr; // 대기 중이면 바로 통로를 연다(Veyra 프로필 다시 만들기 겸)
    std::atomic<bool>* endNow = nullptr;  // 지금 세션을 닫고 대기로
    std::string accessToken;              // 로그에 쓰지 않는다(길이만)
    std::string duidHex;
    std::array<std::uint8_t, 8> accountId{};
    bool haveAccount = false;
    std::filesystem::path logDir;
    std::filesystem::path profileDir;     // 비우면 Veyra 프로필 폴더(dry-run 은 logDir/profile_dry)
    std::string bindIp = "127.0.0.1";
    std::uint16_t ctrlPort = 9295, streamPort = 9296, senkushaPort = 9297, discoveryPort = 9302;
    int runMs = 0;                        // 0 이면 stop 이 설 때까지
    int linkTimeoutMs = 45000, registTimeoutMs = 15000;
    std::function<void(const std::string&)> onLine;
    std::function<std::string(ServeOptions&)> prepare; // 시작 전에 채울 것(실패하면 사유). 창 앱이 쓴다 // 로그 줄마다(창 앱이 상태 표시에 쓴다)
};
// 성공하면 0. 실패하면 error= 를 찍고 0 이 아닌 값
int runServe(const ServeOptions& o, std::atomic<bool>& stop);
}
