#pragma once
// 창 앱 설정: 고른 콘솔, Windows 시작 시 실행, 앱 시작 시 중계 자동 켜기.
#include <filesystem>
#include <string>

namespace vpr {
struct AppSettings {
    std::string duid;          // 비우면 계정의 첫 리모트 플레이 콘솔
    bool runAtLogin = false;
    bool autoStart = false;
    // %LOCALAPPDATA%\veyra-psn-relay\settings.json
    static std::filesystem::path defaultPath();
    bool save(const std::filesystem::path& file) const;
    // 없거나 깨졌으면 기본값
    static AppSettings load(const std::filesystem::path& file);
    bool operator==(const AppSettings& o) const { return duid == o.duid && runAtLogin == o.runAtLogin && autoStart == o.autoStart; }
};
}
