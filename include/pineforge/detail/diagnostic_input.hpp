#pragma once

#include <pineforge/diagnostic_code.hpp>
#include <cstddef>
#include <string_view>

namespace pineforge::detail {

// Exact input recognition, including embedded nulls. State zero is the
// root, intermediate states are below 1000 and accepting states are the
// actual diagnostic IDs. An accepting state can have outgoing edges.
constexpr std::uint16_t input_step(std::uint16_t state, unsigned char byte) noexcept {
    switch ((static_cast<unsigned>(state) << 8) | byte) {
#define PF_INPUT_EDGE(from, input, to) case ((from << 8) | input): return to;
#include <pineforge/detail/diagnostic_edges.hpp>
#undef PF_INPUT_EDGE
    default: return 0;
    }
}

inline constexpr std::size_t max_input_token = 12;

constexpr DiagnosticCode input_code(std::string_view text) noexcept {
    if (text.size() > max_input_token) return DiagnosticCode::none;
    std::uint16_t state = 0;
    for (unsigned char byte : text) {
        state = input_step(state, byte);
        if (!state) return DiagnosticCode::none;
    }
    return state >= 1000 ? static_cast<DiagnosticCode>(state) : DiagnosticCode::none;
}

constexpr DiagnosticCode input_code(char byte) noexcept {
    return input_code(std::string_view(&byte, 1));
}

} // namespace pineforge::detail
