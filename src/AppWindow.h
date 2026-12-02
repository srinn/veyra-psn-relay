#pragma once
// VeyraRelay.exe 의 창: 상태, [PSN 로그인](앱 안 WebView2), [중계 켜기/끄기], 콘솔 선택, 최근 로그, 트레이.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <vector>

namespace vpr {
struct AppArgs {
    bool selftest = false;   // 창을 숨긴 채 만들고 점검한 뒤 끝낸다(표준출력에 selftest=…)
    bool tray = false;       // 트레이로만 시작(Windows 시작 시 실행)
    int holdMs = 0;          // selftest 에서 끝내기 전에 붙잡고 있을 시간(중복 실행 시험용)
    std::string error;       // 모르는 옵션 등
};
AppArgs parseAppArgs(const std::vector<std::wstring>& args);

class AppWindow {
public:
    // 창·트레이를 만든다. hidden 이면 보이지 않게
    bool create(HINSTANCE inst, bool hidden);
    // 메시지 루프. 끝날 때 종료코드
    int loop();
    // 진입점: 인자 해석 → 중복 실행 확인 → 창
    static int run(HINSTANCE inst, const std::vector<std::wstring>& args);
};
// 표준출력(파이프로 넘겨받은 핸들 포함)에 한 줄 쓴다 — WIN32 하위 시스템에서도 시험이 읽을 수 있게
void appOut(const std::string& line);
}
