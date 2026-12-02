// VeyraRelay.exe — Veyra PSN 중계 창 앱 진입점
#include "AppWindow.h"
#include <shellapi.h>
#include <string>
#include <vector>

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    for(int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    if(argv) LocalFree(argv);
    return vpr::AppWindow::run(inst, args);
}
