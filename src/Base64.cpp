#include "Base64.h"
namespace vpr {
std::string base64Encode(const std::uint8_t* d, std::size_t n) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; out.reserve((n + 2) / 3 * 4);
    for(std::size_t i = 0; i < n; i += 3) {
        std::uint32_t v = std::uint32_t(d[i]) << 16;
        if(i + 1 < n) v |= std::uint32_t(d[i + 1]) << 8;
        if(i + 2 < n) v |= d[i + 2];
        out += t[(v >> 18) & 63]; out += t[(v >> 12) & 63];
        out += i + 1 < n ? t[(v >> 6) & 63] : '=';
        out += i + 2 < n ? t[v & 63] : '=';
    }
    return out;
}
std::string accountIdToBase64(std::uint64_t id) {
    std::uint8_t b[8];
    for(int i = 0; i < 8; ++i) b[i] = std::uint8_t(id >> (8 * i));
    return base64Encode(b, 8);
}
}
