#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Declare = void (*)(Host&);
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Probe final : Host {
    Probe() {
        source::PineStrategyConfig config{};
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    Declare prepare = nullptr;
    Declare first_bar = nullptr;
    bool buy = true;
    double limit = market;
    double drawdown = 0;
    int preparations = 0;
    int entries = 0;

    void prepare_script_run(const Bar*, int, bool) override {
        ++preparations;
        if (prepare) prepare(*this);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        ++entries;
        if (first_bar) first_bar(*this);
        drawdown = adapter_.capture_replay_risk_config().max_drawdown;
        strategy_entry("first", buy, limit, market, 1);
    }

    bool check(const char* row, int position, double expected_drawdown = 0) {
        // The second bar crosses a buy limit at 99 as well as filling a market buy.
        const Bar bars[] = {
            {100, 100, 100, 100, 1, 86'400'000},
            {100, 101, 98, 100, 1, 86'460'000},
        };
        preparations = entries = 0;
        run(bars, 2, "1", "1");
        if (last_run_status() || !last_error().empty() || preparations != 1 || entries != 1) {
            std::cerr << "FAIL " << row << ": expected status 0, no error, one preparation and "
                      << "one entry attempt; got " << last_run_status() << ", '" << last_error()
                      << "', " << preparations << ", " << entries << "; limits NOT COMPARED\n";
            return false;
        }
        if (live_position_size() == position && closed_trade_count() == 0
            && drawdown == expected_drawdown) return true;
        std::cerr << "FAIL " << row << ": expected position " << position
                  << ", 0 closed trades and drawdown limit " << expected_drawdown
                  << "; got " << live_position_size() << ", " << closed_trade_count()
                  << ", " << drawdown << '\n';
        return false;
    }
};

void short_only(Host& host) { host.set_pine_risk_direction(source::EntryShortOnly); }

bool check_shorts(const char* row, Declare calls) {
    Probe host;
    host.first_bar = calls;
    bool ok = host.check(row, 0);
    host.buy = false;
    ok &= host.check(row, -1);
    return ok;
}
} // namespace

int main() {
    Probe blocked;
    blocked.prepare = short_only;
    bool ok = blocked.check("market buy", 0);
    Probe priced;
    priced.prepare = short_only;
    priced.limit = 99;
    ok &= priced.check("limit buy", 0);
    priced.prepare = nullptr;
    ok &= priced.check("same limit without the restriction", 1);

    Probe reused;
    reused.prepare = [](Host& h) { h.set_pine_risk_direction(source::EntryLongOnly); };
    ok &= reused.check("long only", 1);
    reused.prepare = short_only;
    reused.buy = false;
    ok &= reused.check("short only on the next run", -1);

    ok &= check_shorts("short then all", [](Host& h) {
        short_only(h);
        h.set_pine_risk_direction(source::EntryBoth);
    });
    ok &= check_shorts("all then short", [](Host& h) {
        h.set_pine_risk_direction(source::EntryBoth);
        short_only(h);
    });

    Probe stored;
    short_only(stored);
    stored.prepare = [](Host& h) { h.set_pine_risk_direction(source::EntryBoth); };
    ok &= stored.check("host blocks buys", 0);
    stored.prepare = nullptr;
    ok &= stored.check("host still blocks buys", 0);

    Probe loss;
    loss.set_pine_risk_max_drawdown(50, false);
    loss.prepare = [](Host& h) { h.set_pine_risk_max_drawdown(10, false); };
    ok &= loss.check("prepared drawdown", 1, 10);
    loss.prepare = nullptr;
    ok &= loss.check("host drawdown again", 1, 50);
    return ok ? 0 : 1;
}
