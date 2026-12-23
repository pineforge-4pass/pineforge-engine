// The digest's rounds by the processor's own instructions against the plain ones. A program only
// ever takes one of the two ways, so no digest that it computes can tell them apart.
#include "../src/sha256.cpp"

#include <iostream>
#include <random>
#include <vector>

int main() {
#ifdef PINEFORGE_SHA256_INSTRUCTIONS
    using namespace pineforge::report_sink;
    if (has_sha_instructions()) {
        std::mt19937_64 dice(20261223);
        for (int round = 0; round < 50000; ++round) {
            const std::size_t blocks = 1 + dice() % 5, at = dice() % 16;
            std::vector<std::uint8_t> data(at + 64 * blocks);
            for (auto& byte : data) byte = static_cast<std::uint8_t>(dice());
            std::array<std::uint32_t, 8> plain;
            for (auto& word : plain) word = static_cast<std::uint32_t>(dice());
            auto quick = plain;
            for (std::size_t i = 0; i < blocks; ++i) compress_plain(plain.data(), data.data() + at + 64 * i);
            compress_instructions(quick.data(), data.data() + at, blocks);
            if (plain != quick) {
                std::cerr << "test_sha256_instructions: other words after " << blocks << " blocks\n";
                return 1;
            }
        }
        std::cout << "test_sha256_instructions: the same words both ways\n";
        return 0;
    }
#endif
    std::cout << "test_sha256_instructions: nothing to compare, this processor has the plain way only\n";
    return 0;
}
