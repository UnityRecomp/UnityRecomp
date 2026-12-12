// Compile twice, with the current decoder and with the backed-up decoder.
#ifndef DECODER_SOURCE
#define DECODER_SOURCE "../../recomp/winbuild/texture_decode_compat.cpp"
#endif
#include DECODER_SOURCE
#include <chrono>
#include <cstdio>
#include <vector>

void recomp::Log(const char*, ...) {}

namespace
{
    uint64_t Hash(const std::vector<uint8_t>& bytes)
    {
        uint64_t result = 14695981039346656037ULL;
        for (auto byte : bytes)
            result = (result ^ byte) * 1099511628211ULL;
        return result;
    }
}

int main()
{
    const int formats[] = {34, 41, 42, 43, 44, 45, 46, 47};
    uint32_t seed = 42;
    std::vector<uint8_t> input(1024 * 1024);
    for (auto& byte : input)
    {
        seed = seed * 1664525U + 1013904223U;
        byte = uint8_t(seed >> 24);
    }
    for (const auto format : formats)
    {
        for (auto size : {4, 7, 19})
        {
            for (auto dst : {3, size, size + 5})
            {
                std::vector<uint8_t> output(size_t(dst) * (dst + 1) * 4, 0xcc);
                DecodeImage(format, size, size + 2, input.data(), dst, dst + 1, output.data());
                printf("pixels %d %d %d %016llx\n", format, size, dst, static_cast<unsigned long long>(Hash(output)));
            }
        }
    }
    std::vector<uint8_t> output(1024 * 1024 * 4);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 24; ++i)
        DecodeImage(47, 1024, 1024, input.data(), 1024, 1024, output.data());
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    printf("benchmark %.3f %016llx\n", elapsed.count() / 24, static_cast<unsigned long long>(Hash(output)));
}
