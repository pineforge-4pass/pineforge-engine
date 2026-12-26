// Sha256::update_both() takes bytes of two digests at once. They have to be the digests that update() gives by itself,
// wherever the bytes begin and end and however they are shared out over the calls. test_two_digests_one_by_one is this
// file as every processor without the SHA instructions of x86 has it. test_two_digests.py asks both programs for the
// digests of parts of a file and holds them against those of Python's hashlib.
#include "../src/sha256.cpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <string_view>

namespace {
using pineforge::report_sink::Sha256;

// Takes up to `size` bytes off the front.
std::string_view front(std::string_view& bytes, std::size_t size) {
    const auto taken = bytes.substr(0, size);
    bytes.remove_prefix(taken.size());
    return taken;
}

bool agrees_with_update() {
    std::mt19937_64 dice(20261227);
    const auto up_to = [&](std::size_t most) { return static_cast<std::size_t>(dice() % (most + 1)); };
    std::string data(300'000, '\0');
    for (char& byte : data) byte = static_cast<char>(dice());
    // Most calls have less than a few blocks, some have many.
    const auto length = [&] { return up_to(up_to(9) ? 400 : 40'000); };
    for (int round = 0; round < 20'000; ++round) {
        Sha256 one, other, alone, other_alone;
        std::string calls;
        for (auto more = 1 + up_to(4); more; --more) {
            const auto size = length(), others = length();
            const auto bytes = std::string_view(data).substr(up_to(data.size() - size), size);
            const auto other_bytes = std::string_view(data).substr(up_to(data.size() - others), others);
            Sha256::update_both(one, bytes, other, other_bytes);
            alone.update(bytes);
            other_alone.update(other_bytes);
            calls += ' ' + std::to_string(size) + '/' + std::to_string(others);
            if (one.digest() == alone.digest() && other.digest() == other_alone.digest()) continue;
            std::cerr << "FAIL round " << round << ": other digests after the calls with" << calls << " bytes\n";
            return false;
        }
    }
    return true;
}

// For each line of the input the digests of two parts of the file: where each part begins, how long it is, and then how
// many bytes of both go into the calls. The last call has the rest.
void tell_digests(const char* path) {
    std::ifstream file(path, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream numbers(line);
        std::size_t from = 0, size = 0, other_from = 0, other_size = 0;
        numbers >> from >> size >> other_from >> other_size;
        auto bytes = std::string_view(data).substr(from, size);
        auto others = std::string_view(data).substr(other_from, other_size);
        Sha256 one, other;
        for (std::size_t step = 0, other_step = 0; numbers >> step >> other_step;)
            Sha256::update_both(one, front(bytes, step), other, front(others, other_step));
        Sha256::update_both(one, bytes, other, others);
        std::cout << one.hex_digest() << ' ' << other.hex_digest() << '\n';
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        tell_digests(argv[1]);
        return 0;
    }
#ifdef PINEFORGE_SHA256_TWO_AT_ONCE
    std::cout << (pineforge::report_sink::has_sha_instructions()
                      ? "two digests at once\n" : "one after the other: this processor has no SHA instructions\n");
#else
    std::cout << "one after the other\n";
#endif
    return agrees_with_update() ? 0 : 1;
}
