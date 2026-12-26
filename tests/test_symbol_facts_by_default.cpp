#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;

struct Host final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}
    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }
};

const Bar bars[] = {{100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60000},
                    {100, 101, 99, 100, 1, 120000}};

// These are the five defaults in SymInfo, in the order the warning names them.
constexpr auto all = R"({"session":"24x7","timezone":"UTC","mintick":0.01,"pointvalue":1,"currency":"USD"})";
constexpr auto except_tick = R"({"session":"24x7","timezone":"UTC","pointvalue":1,"currency":"USD"})";

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void expect(Host& host, const std::string& facts) {
    const std::string wanted = facts.empty() ? "[]" :
        R"([{"args":{"facts":)" + facts + R"(,"hint":"give them in the --syminfo file, or before the run)"
        R"( with the strategy_set_syminfo functions"},"code":"symbol_facts_by_default"}])";
    const char* got = strategy_get_run_warnings(host.handle());
    require(got && wanted == got, "expected " + wanted + ", got " + (got ? got : "null"));
}

void history(Host& host, const std::string& facts) {
    host.run(bars, 3, "1", "1");
    require(host.last_run_status() == 0, host.last_error());
    expect(host, facts);
}

void defaults_and_explicit_values() {
    Host missing;
    expect(missing, "");
    history(missing, all);

    Host supplied;
    supplied.set_syminfo_session("24x7");
    supplied.set_syminfo_timezone("UTC");
    supplied.set_syminfo_mintick(0.01);
    supplied.set_syminfo_pointvalue(1);
    require(supplied.set_syminfo_string("currency", "USD"), "setting currency");
    history(supplied, "");
    require(missing.broker_state_hash() == supplied.broker_state_hash(),
            "naming the defaults changed the state hash");
}

void same_handle() {
    Host host;
    require(strategy_set_syminfo_string(host.handle(), "timezone", "UTC") == 0, "setting timezone");
    require(strategy_set_syminfo_string(host.handle(), "currency", "USD") == 0, "setting currency");
    strategy_set_syminfo_metadata(host.handle(), "mintick", 0.01);
    strategy_set_syminfo_metadata(host.handle(), "pointvalue", 1);
    history(host, R"({"session":"24x7"})");
    history(host, R"({"session":"24x7"})");
    require(host.set_syminfo_string("session", "24x7"), "setting session");
    history(host, "");
}

// A program that hands run() the whole record of its symbol gives every fact in it.
void whole_record() {
    Host host;
    host.run(bars, 3, "1", "1", {}, SymInfo{});
    require(host.last_run_status() == 0, host.last_error());
    expect(host, "");
}

void price_steps() {
    Host pair;
    pair.set_syminfo_metadata("pricescale", 100);
    history(pair, all);
    pair.set_syminfo_metadata("minmove", 1);
    history(pair, except_tick);

    Host bands;
    const double threshold[] = {100};
    const double ticks[] = {0.01, 0.05};
    bands.set_price_tick_table(threshold, ticks, 1);
    // expectation corrected: except_tick -> all, because a script counts in one step at every price
    // (test_order_one_tick.cpp), and with a table alone that is 0.01.
    history(bands, all);
    bands.set_syminfo_mintick(0.05);
    history(bands, except_tick);
}

void live() {
    Host host;
    strategy_set_syminfo_timezone(host.handle(), "UTC");
    strategy_set_syminfo_pointvalue(host.handle(), 1);
    require(strategy_set_syminfo_string(host.handle(), "currency", "USD") == 0, "setting currency");
    require(host.stream_begin(bars, 2, "1", "1"), "starting the stream");
    constexpr auto facts = R"({"session":"24x7","mintick":0.01})";
    expect(host, facts);
    require(host.stream_push_bar(bars[2]), "adding a live bar");
    expect(host, facts);
    require(host.stream_end(), "ending the stream");
}
} // namespace

int main() {
    defaults_and_explicit_values();
    same_handle();
    whole_record();
    price_steps();
    live();
}
