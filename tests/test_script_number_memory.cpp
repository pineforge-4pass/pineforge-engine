// SPDX-License-Identifier: Apache-2.0
// A number that becomes a text of a script is whole, or the run ends with the
// code for memory. A text stream that gets no memory keeps the letters it has
// and tells nobody.
#include "fail_alloc_seam.hpp"

#include <pineforge/native_module.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/str_utils.hpp>

#include <cassert>
#include <cstddef>
#include <locale>
#include <new>
#include <string>

namespace {

// No price has more than 2^63 units, and a tick of 0.25 has hundredths: 2^70 is written
// with 20 letters. A text has room for 15 (libstdc++) or 22 (libc++) before it asks for memory.
constexpr double price = 1180591620717411303424.0;
constexpr const char* price_text = "92233720368547760.00";

class PriceTextHost : public pineforge::source::PineStrategyHost {
public:
    std::size_t fail_at = 0;
    std::string text;

    void on_source_bar(const pineforge::Bar&) override {
        const fail_alloc::Scope allocation(fail_at);
        text = pineforge::pine_str_tostring(price, "mintick", 0.25);
    }
};

void price_row() {
    const pineforge::Bar bars[] = {
        {100, 101, 99, 100, 1, 60000},
        {100, 101, 99, 100, 1, 120000},
    };
    std::size_t nth = 1;
    for (;; ++nth) {
        PriceTextHost host;
        host.fail_at = nth;
        host.run(bars, 2);
        const std::string code = strategy_get_last_error_code(static_cast<pineforge::BacktestEngine*>(&host));
        if (!fail_alloc::refusals()) {
            assert(code.empty() && host.text == price_text);
            break;
        }
        assert(code == "out_of_memory");
    }
    // The text itself needs memory where a short one has no room for it.
    assert(nth > 1 || std::string().capacity() >= std::string(price_text).size());
}

// The text of a zone has nine letters at most, and a stream has room for them.
// But the first number that is written in a locale can need memory as well.
void zone_row() {
    for (std::size_t nth = 1;; ++nth) {
        std::locale::global(std::locale(std::locale::classic(), new std::numpunct<char>));
        std::string zone;
        bool threw = false;
        {
            const fail_alloc::Scope allocation(nth);
            try {
                zone = pineforge::normalize_timezone_for_posix("UTC+5:30");
            } catch (const std::bad_alloc&) {
                threw = true;
            }
        }
        assert(threw || zone == "UTC-5:30");
        if (!fail_alloc::refusals()) break;
    }
}

} // namespace

int main() {
    price_row();
    zone_row();
}
