#pragma once
// 공식 Veyra 의 PS5 페어링 프로필(src/remoteplay/ProfileStore.cpp, 'VRP' 판 2)과 같은 형식으로 쓴다.
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace vpr {
struct VeyraProfile {
    std::string host = "127.0.0.1";
    std::uint32_t width = 1920, height = 1080, fps = 60, bitrateKbps = 15000, codec = 0; // codec: 0 H264, 1 H265, 2 H265 HDR
    std::array<std::uint8_t, 8> accountId{};
    std::array<std::uint8_t, 16> registrationKey{};
    std::array<std::uint8_t, 16> sessionKey{};
    bool viewOnly = false;
    std::string consoleId; // MAC 12자 소문자 16진수, 비워도 됨
};
struct ProfileWriteResult { bool ok = false; std::string error; std::filesystem::path path; };

// %LOCALAPPDATA%\Veyra\remoteplay
std::filesystem::path veyraProfileDirectory();
// Veyra 와 같은 검사(호스트·영상 설정·consoleId)
std::optional<std::string> validateProfile(const VeyraProfile& p);
// 평문 직렬화(DPAPI 이전) — 시험용으로 따로 둔다
std::string serializeProfile(const VeyraProfile& p);
std::optional<VeyraProfile> parseProfile(const std::string& plain);
// dir 에 <id>.dat 로 쓴다. id 가 비면 32자 무작위 16진수. 기존 파일은 덮어쓰지 않는다(같은 id 를 준 경우만 교체).
ProfileWriteResult writeVeyraProfile(const VeyraProfile& p, const std::filesystem::path& dir, std::string id = "");
std::optional<VeyraProfile> readVeyraProfile(const std::filesystem::path& file);
}
