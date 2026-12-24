// The name of a setting that an earlier version took stops the next run before
// its first bar, through both setting calls. The error says what the setting
// did and what to give instead, whatever the value is. A name the engine
// never knew stops nothing.
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <string>

using namespace pineforge;

namespace {
int failures = 0;
#define CHECK(expr, name) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL %d: %s: %s\n", __LINE__, (name), #expr); ++failures; } } while (false)

const Bar bars[] = {{100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60000}};

struct Host : source::PineStrategyHost {
    int calculations = 0;
    void on_source_bar(const Bar&) override { ++calculations; }
    double number(const char* name) const { return get_syminfo_metadata(name); }
};

pf_strategy_t handle_of(BacktestEngine& engine) { return static_cast<pf_strategy_t>(&engine); }

struct Removed {
    const char* name;
    const char* text;     // a text value that is refused
    const char* sentence; // its own part of the error
};

const Removed removed[] = {
    {"session_legs", "leg", "a comma begins a day, U continues it. Leave it out."},
    {"chart_ema_na_warmup", "1", "For earlier values start the data earlier, and leave it out."},
    {"intraday_cap_skip_noop_market_fills", "leg", "Only fills count. Leave it out."},
    {"intraday_cap_defer_pooc_close", "leg", "The order rules decide that. Leave it out."},
    {"intraday_cap_count_pooc_full_close_fills", "leg", "Every fill counts. Leave it out."},
    {"flat_retained_child_fresh_parent_order", "leg",
     "Their price, side and place decide that. Leave it out."},
    {"security_range_start_na_warmup", "leg", "Give security_range_start_ms instead."},
    {"historical_security_lookahead_projection", "leg",
     "The request itself decides that. Leave it out."},
    {"security_chart_only_range", "leg", "in every run. Leave it out."},
    {"margin_zero_cover_full_liquidation", "leg", "The margin rules decide that. Leave it out."},
    {"day_starts_before_first_trade", "leg",
     "give the hours 1700-1700; for one that starts with the first trade leave it out."},
};

void check_refused(Host& host, const Removed& setting) {
    const auto handle = handle_of(host);
    const std::string name = setting.name;
    const auto refused = [&] {
        return strategy_last_run_status(handle) == 1
            && std::string(strategy_get_last_error_code(handle)) == "setting_rejected"
            && std::string(strategy_get_last_error_args(handle))
                == "{\"input\":\"" + name + "\",\"reason\":\"removed\"}";
    };
    CHECK(refused(), setting.name);
    const std::string error = strategy_get_last_error(handle);
    CHECK(error.find(name + " is no longer a setting. ") != std::string::npos, setting.name);
    CHECK(error.find(setting.sentence) != std::string::npos, setting.name);
    host.run(bars, 2, "1", "1");
    CHECK(refused(), setting.name);
    CHECK(host.calculations == 0, setting.name);
}

void as_a_number() {
    for (const auto& setting : removed) {
        for (double value : {0.0, 1.0}) {
            Host host;
            strategy_set_syminfo_metadata(handle_of(host), setting.name, value);
            check_refused(host, setting);
        }
    }
}

void as_text() {
    for (const auto& setting : removed) {
        Host host;
        CHECK(strategy_set_syminfo_string(handle_of(host), setting.name, setting.text) == -1,
              setting.name);
        check_refused(host, setting);
    }
}

void unknown() {
    Host host;
    const auto handle = handle_of(host);
    strategy_set_syminfo_metadata(handle, "made_up_setting", 5);
    // expectation corrected: -1 -> 0, because "Any other name, such as "sector",
    // is a text for the script alone" (strategy_set_syminfo_string, pineforge.h).
    CHECK(strategy_set_syminfo_string(handle, "made_up_setting", "leg") == 0, "made_up_setting");
    host.run(bars, 2, "1", "1");
    CHECK(host.last_error().empty(), "made_up_setting");
    CHECK(host.calculations == 2, "made_up_setting");
    CHECK(host.number("made_up_setting") == 5, "made_up_setting");
}

// A host without the source layer has no old settings: each name is unknown.
void without_the_source_layer() {
    struct Native : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    const auto handle = handle_of(host);
    CHECK(strategy_set_syminfo_string(handle, "session_legs", "leg") == -1, "session_legs");
    CHECK(strategy_last_run_status(handle) == 0, "session_legs");
}
} // namespace

int main() {
    as_a_number();
    as_text();
    unknown();
    without_the_source_layer();
    return failures != 0;
}
