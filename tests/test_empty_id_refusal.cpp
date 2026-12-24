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

struct ExitRow {
    const char* name;
    int units;             // held when the exit is called
    bool stops;            // the exit stops the run
    bool waits = false;    // the exit comes right behind its entry, which still waits
    const char* of = "L";  // the entry that the exit names
};

constexpr ExitRow exits[] = {
    // Recorded on TradingView (P15 reading).
    {"exit_flat", 0, false},
    // Recorded on TradingView (P15 reading).
    {"exit_long", 1, true},
    // Recorded on TradingView (P15 reading).
    {"exit_short", -1, true},
    // Recorded on TradingView (eix1): nothing is held, and the entry that the exit names waits.
    {"exit_waiting", 0, true, true},
    // Recorded on TradingView (eix2): a lot is open, but nothing of the name that the exit gives.
    {"exit_other", 1, false, false, "M"},
};

struct ExitProbe final : Host {
    explicit ExitProbe(const ExitRow& row) : Host(Amount::Fixed), row(row) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        ++callbacks;
        if (last_bar == 0 && row.units != 0) {
            strategy_entry("L", row.units > 0);
            return;
        }
        if (last_bar != exit_bar()) return;
        if (row.waits) strategy_entry("L", true);
        before = live_position_size();
        pending = pending_order_count();
        prior_fills = fills.size();
        strategy_exit("", row.of, 105, 95);
        returned = true;
    }

    int exit_bar() const { return row.units == 0 ? 0 : 1; }

    bool check() {
        const Bar bars[] = {flat(0, 100), flat(1, 100)};
        run(bars, 2, "1", "1");
        const std::size_t lots = row.units == 0 ? 0 : 1;
        if (before != row.units || pending != row.waits || prior_fills != lots) {
            std::cerr << "NOT COMPARED " << row.name << ": position before exit " << before
                      << '/' << row.units << ", pending " << pending << '/' << row.waits << ", fills "
                      << prior_fills << '/' << lots << ", error '" << last_error() << "'\n";
            return false;
        }
        const std::string code = pineforge::run_failure_code_of(*this);
        const std::string args = pineforge::run_failure_args_of(*this);
        const bool outcome = !row.stops
            ? returned && last_run_status() == 0 && native_state().kind == NativeLifecycleKind::Completed
                && last_error().empty() && code.empty() && args.empty()
            : !returned && last_run_status() == 1 && native_state().kind == NativeLifecycleKind::Failed
                && code == "pine_invalid_argument"
                && args == R"({"argument":"RE10130","function":"strategy.exit","rule":"unsupported_combination"})";
        const int last = row.stops ? exit_bar() : 1;
        if (outcome && callbacks == last + 1 && last_bar == last && fills.size() == prior_fills
            && closed_trade_count() == 0 && (row.waits || pending_order_count() == 0)
            && live_position_size() == row.units && physical_position().lot_count == lots
            && (!lots || (open_trade_entry_id(0) == "L" && open_trade_size(0) == row.units)))
            return true;
        std::cerr << "FAIL " << row.name << ": expected " << (row.stops ? "RE10130" : "completion")
                  << ", got '" << code << "' " << args << ", callbacks " << callbacks << '/' << last + 1
                  << ", fills " << fills.size() << '/' << prior_fills << ", position "
                  << live_position_size() << '/' << row.units << ", closed " << closed_trade_count()
                  << "/0, pending " << pending_order_count() << "/0, error '" << last_error() << "'\n";
        return false;
    }

    const ExitRow& row;
    double before = missing;
    int callbacks = 0, pending = -1;
    std::size_t prior_fills = 0;
    bool returned = false;
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        for (const auto& row : cases)
            if (std::string_view(argv[1]) == row.name) return Probe(row).check() ? 0 : 1;
        for (const auto& row : exits)
            if (std::string_view(argv[1]) == row.name) return ExitProbe(row).check() ? 0 : 1;
    }
    std::cerr << "NOT COMPARED: expected one of entry, order, exit_flat, exit_long, exit_short, exit_waiting, exit_other; got "
              << (argc == 2 ? argv[1] : "wrong argument count") << '\n';
    return 2;
}
