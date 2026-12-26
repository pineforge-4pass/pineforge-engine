#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pineforge {
namespace report_sink {

// FIPS 180-4 SHA-256. Finalization reads a copy, so a digest query neither
// consumes the prefix nor changes the bytes a later update will hash.
class Sha256 {
public:
    Sha256() noexcept;
    void update(std::string_view bytes);
    // The same as one.update(bytes) and then other.update(others), in less time than both. In one digest each step waits
    // for the last one. x86 processors with the SHA instructions take the steps of the other digest meanwhile.
    static void update_both(Sha256& one, std::string_view bytes, Sha256& other, std::string_view others);
    std::array<std::uint8_t, 32> digest() const noexcept;
    std::string hex_digest() const;

private:
    void compress(const std::uint8_t* data, std::size_t blocks) noexcept;

    std::array<std::uint32_t, 8> words_;
    std::array<std::uint8_t, 64> block_{};
    std::size_t used_ = 0;
    std::uint64_t bytes_ = 0;
};

} // namespace report_sink
} // namespace pineforge
