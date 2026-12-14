// SPDX-License-Identifier: Apache-2.0
#include "entry_amount_fixture.hpp"

#include <pineforge/run_failure.hpp>

#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace entry_amount;

struct Row {
    const char* name;
    const char* code;
    void (*send)(Host&);
};

constexpr Row cases[] = {
    // recorded (probe scrb, case ilp5e: an empty entry id is refused with RE10131; report line 34, sha256
    // de6c3c7b01e152d20c330bbd84dddebc5439784e25b85a1e193574baf578d988)
    {"entry", "RE10131", [](Host& host) { host.strategy_entry("", true); }},
    // recorded (probe scrb, case ilp5o: an empty order id is refused with RE10129; report line 34, sha256
    // de6c3c7b01e152d20c330bbd84dddebc5439784e25b85a1e193574baf578d988)
    {"order", "RE10129", [](Host& host) { host.strategy_order("", false, 1); }},
    // recorded (probe scrb, case ilp5x: an empty exit id is refused with RE10130; report line 34, sha256
    // de6c3c7b01e152d20c330bbd84dddebc5439784e25b85a1e193574baf578d988)
    {"exit", "RE10130", [](Host& host) { host.strategy_exit("", "L", 105, 95); }},
};

struct Probe final : Host {
    explicit Probe(const Row& row) : Host(Amount::Fixed), row(row) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        row.send(*this);
        returned = true;
    }

    bool check() {
        const Bar bars[] = {flat(0, 100), flat(1, 100)};
        run(bars, 2, "1", "1");
        if (last_bar < 0) {
            std::cerr << "NOT COMPARED " << row.name << ": first bar " << last_bar
                      << "/0, error '" << last_error() << "'\n";
            return false;
        }
        const std::string expected = std::string("{\"argument\":\"") + row.code
            + "\",\"function\":\"strategy." + row.name + "\",\"rule\":\"unsupported_combination\"}";
        const std::string args = pineforge::run_failure_args_of(*this);
        const std::string code = pineforge::run_failure_code_of(*this);
        if (last_bar == 0 && !returned && last_run_status() == 1
            && native_state().kind == NativeLifecycleKind::Failed
            && code == "pine_invalid_argument" && args == expected
            && fills.empty() && live_position_size() == 0 && closed_trade_count() == 0
            && pending_order_count() == 0) return true;
        std::cerr << "FAIL " << row.name << ": expected pine_invalid_argument " << expected
                  << ", got " << code << ' ' << args << ", bar " << last_bar << "/0, returned "
                  << returned << "/0, status " << last_run_status() << "/1, fills " << fills.size()
                  << "/0, position " << live_position_size() << "/0, closed " << closed_trade_count()
                  << "/0, pending " << pending_order_count() << "/0, error '" << last_error() << "'\n";
        return false;
    }

    const Row& row;
    bool returned = false;
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 2)
        for (const auto& row : cases)
            if (std::string_view(argv[1]) == row.name) return Probe(row).check() ? 0 : 1;
    std::cerr << "NOT COMPARED: expected one of entry, order, exit; got "
              << (argc == 2 ? argv[1] : "wrong argument count") << '\n';
    return 2;
}
