#pragma once
#include <cstdint>
#include <string>
#include <vector>
namespace vpr {
std::string base64Encode(const std::uint8_t* data, std::size_t size);
// 8바이트 리틀엔디언으로 바꿔 Base64(12자)로 만든다 — PSN Account ID 형식
std::string accountIdToBase64(std::uint64_t id);
}
