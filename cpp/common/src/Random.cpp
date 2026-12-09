#include <array>
#include <random>

#include "openstreamer/Util.h"

namespace openstreamer {

namespace {
// std::random_device is backed by the OS CSPRNG on MSVC (rand_s) and libstdc++ (getrandom).
uint32_t secureRandom32() {
    thread_local std::random_device rd;
    return rd();
}
}  // namespace

std::string randomHex(size_t bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    uint32_t word = 0;
    for (size_t i = 0; i < bytes; ++i) {
        if (i % 4 == 0) word = secureRandom32();
        const auto b = static_cast<uint8_t>(word & 0xff);
        word >>= 8;
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0f]);
    }
    return out;
}

std::string newUuid() {
    std::string h = randomHex(16);
    h[12] = '4';                                                   // version 4
    h[16] = "89ab"[std::stoi(std::string(1, h[16]), nullptr, 16) & 0x3];  // variant 10xx
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) +
           "-" + h.substr(20, 12);
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

}  // namespace openstreamer
