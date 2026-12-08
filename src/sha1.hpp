#pragma once
#include <array>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

inline std::string sha1(std::string_view input) {
    std::string data(input);
    const std::uint64_t bits = std::uint64_t(data.size()) * 8;
    data.push_back(char(0x80));
    while (data.size() % 64 != 56) data.push_back(0);
    for (int i = 7; i >= 0; --i) data.push_back(char(bits >> (i * 8)));
    std::array<std::uint32_t, 5> h{0x67452301,0xefcdab89,0x98badcfe,0x10325476,0xc3d2e1f0};
    auto rot = [](std::uint32_t n, unsigned k) { return (n << k) | (n >> (32-k)); };
    for (std::size_t offset = 0; offset < data.size(); offset += 64) {
        std::array<std::uint32_t, 80> w{};
        for (std::size_t i = 0; i < 64; ++i)
            w[i/4] = (w[i/4] << 8) | static_cast<unsigned char>(data[offset+i]);
        for (int i = 16; i < 80; ++i) w[i] = rot(w[i-3]^w[i-8]^w[i-14]^w[i-16], 1);
        auto [a,b,c,d,e] = h;
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) { f = (b&c)|(~b&d); k = 0x5a827999; }
            else if (i < 40) { f = b^c^d; k = 0x6ed9eba1; }
            else if (i < 60) { f = (b&c)|(b&d)|(c&d); k = 0x8f1bbcdc; }
            else { f = b^c^d; k = 0xca62c1d6; }
            auto next = rot(a,5) + f + e + k + w[i];
            e=d; d=c; c=rot(b,30); b=a; a=next;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e;
    }
    std::ostringstream out;
    for (auto part : h) out << std::hex << std::setfill('0') << std::setw(8) << part;
    return out.str();
}
