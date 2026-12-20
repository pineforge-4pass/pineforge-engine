// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using namespace pineforge::source;
using Phase = NativePathPhase;

struct Expected {
    std::string label;
    std::size_t bar;
    Phase phase;
    double price;
    double opened;
    double closed = 0;
};

struct Replay final : PineStrategyHost {
    explicit Replay(PineStrategyConfig settings = {}) {
        settings.varip_storage = PineVaripStorage::OutsideStore;
        settings.src_series_active = true;
        configure_pine_strategy(settings);
        set_syminfo_mintick(1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    std::function<void(Replay&, int)> send;
    std::vector<double> prices;
    std::vector<native_order::ExecutionAppliedEvent> fills;

    void on_source_bar(const Bar& bar) override {
        prices.push_back(bar.close);
        send(*this, static_cast<int>(prices.size()));
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back(event);
    }

    bool expect(const char* name, const std::vector<Bar>& bars, const std::vector<double>& quotes,
                const std::vector<Expected>& orders, const char* period = "1") {
        run(bars.data(), static_cast<int>(bars.size()), period, period, false);
        if (!last_error().empty() || prices.size() != quotes.size() || fills.size() != orders.size()) {
            std::cerr << "NOT COMPARED " << name << ": calculations " << prices.size()
                      << " expected " << quotes.size() << ", fills " << fills.size()
                      << " expected " << orders.size() << ' ' << last_error() << '\n';
            return false;
        }
        for (std::size_t i = 0; i < quotes.size(); ++i) {
            if (prices[i] != quotes[i]) {
                std::cerr << "FAIL " << name << ": quote " << i << " expected "
                          << quotes[i] << " got " << prices[i] << '\n';
                return false;
            }
        }
        for (std::size_t i = 0; i < orders.size(); ++i) {
            const auto& want = orders[i];
            const auto& got = fills[i];
            const auto time = bars.at(want.bar).timestamp;
            if (got.request().label != want.label || got.interval_open_ms() != time
                || (want.phase == Phase::Open && got.effective_time_ms() != time)
                || got.cursor.point.path_phase != want.phase || got.resolved_price != want.price
                || got.opened_units != want.opened || got.closed_units != want.closed) {
                std::cerr << "FAIL " << name << ": fill " << i << " expected " << want.label
                          << " at " << want.price << " on bar " << want.bar << ", got "
                          << got.request().label << " at " << got.resolved_price
                          << " on bar " << got.interval_index() << '\n';
                return false;
            }
        }
        return true;
    }
};

const std::vector<Bar> minutes{
    {43, 47, 35, 44, 8, 0}, {49, 53, 46, 51, 7, 60000},
    {41, 48, 40, 45, 9, 120000}, {52, 59, 50, 54, 6, 180000}};

bool turn_at_open() {
    Replay host;
    host.send = [](Replay& h, int n) {
        if (n == 1) h.strategy_entry("rise", true, na<double>(), na<double>(), 3);
        if (n == 2) h.strategy_entry("fall", false, na<double>(), na<double>(), 2);
    };
    // Rules 3a and 4: sell 3 + 2 at the next open, closing 3 and opening -2.
    return host.expect("turn", minutes, {44, 51, 45, 54},
                       {{"rise", 1, Phase::Open, 49, 3}, {"fall", 2, Phase::Open, 41, -2, 3}});
}

bool reuse_after_sale() {
    Replay host;
    host.send = [](Replay& h, int n) {
        if (n == 1 || n == 3) h.strategy_entry("loop", true, na<double>(), na<double>(), 2);
        if (n == 2) h.strategy_close("loop");
    };
    // Rules 3a, 5 and 7: 0 + 2 - 2 + 2 over three successive opens.
    return host.expect("reuse", minutes, {44, 51, 45, 54},
                       {{"loop", 1, Phase::Open, 49, 2},
                        {"Close entry(s) order strategy.close_0", 2, Phase::Open, 41, 0, 2},
                        {"loop", 3, Phase::Open, 52, 2}});
}

bool bids_after_low() {
    PineStrategyConfig settings{};
    settings.pyramiding = 3;
    Replay host(settings);
    host.send = [](Replay& h, int n) {
        if (n == 1) h.strategy_entry("upper", true, 42, na<double>(), 3);
        if (n == 2) h.strategy_entry("middle", true, 39, na<double>(), 2);
        if (n == 3) h.strategy_entry("lower", true, 37, na<double>(), 4);
    };
    // Rules 1, 3a and 13: 35 predates the bids. 46 > 42, then the gap
    // to 41 improves the first bid by one; 40 > 39 and 50 > 37.
    return host.expect("bids", minutes, {44, 51, 45, 54}, {{"upper", 2, Phase::Open, 41, 3}});
}

bool split_session(bool every_point) {
    constexpr std::int64_t minute = 60000;
    const std::vector<Bar> bars{
        {63, 65, 58, 64, 7, 1430 * minute}, {68, 75, 66, 73, 5, 1440 * minute},
        {81, 81, 81, 81, 6, 1860 * minute}, {83, 89, 82, 87, 9, 1870 * minute}};
    PineStrategyConfig settings{};
    settings.calc_on_every_history_tick = every_point;
    settings.pyramiding = 12;
    Replay host(settings);
    host.set_syminfo_session("2350-0010,0700-0720");
    host.send = [](Replay& h, int n) {
        if (h.pine_bar_index() < 3)
            h.strategy_entry("leg" + std::to_string(n), true, na<double>(), na<double>(), 2);
    };

    // Rules 3 and 3a: three closing calls buy 3 * 2 at the next
    // traded opens. No calculation or fill in the overnight break.
    if (!every_point)
        return host.expect("session closes", bars, {64, 73, 81, 87},
                           {{"leg1", 1, Phase::Open, 68, 2}, {"leg2", 2, Phase::Open, 81, 2},
                            {"leg3", 3, Phase::Open, 83, 2}}, "10");

    // Rules 1, 2 and 24: 2 < 5 gives high first, 2 < 7 gives low
    // first, and 0 = 0 gives low first even on a flat bar. Each close
    // waits one open; that open's own order then fills in round two.
    return host.expect("session points", bars,
                       {63, 65, 58, 64, 68, 66, 75, 73, 81, 81, 81, 81, 83, 82, 89, 87},
                       {{"leg1", 0, Phase::Open, 63, 2}, {"leg2", 0, Phase::High, 65, 2},
                        {"leg3", 0, Phase::Low, 58, 2}, {"leg4", 1, Phase::Open, 68, 2},
                        {"leg5", 1, Phase::Open, 68, 2}, {"leg6", 1, Phase::Low, 66, 2},
                        {"leg7", 1, Phase::High, 75, 2}, {"leg8", 2, Phase::Open, 81, 2},
                        {"leg9", 2, Phase::Open, 81, 2}, {"leg10", 2, Phase::Low, 81, 2},
                        {"leg11", 2, Phase::High, 81, 2}, {"leg12", 3, Phase::Open, 83, 2}}, "10");
}

struct ClockReads final : PineStrategyHost {
    std::vector<compat::pine::Calculation> rounds;

    void on_source_bar(const Bar&) override {
        rounds.push_back(fixture_cap_calculation());
    }

    bool same_day_key(std::int64_t time, std::int64_t expected) const {
        return adapter_.chart_day_key(time) == expected && fixture_chart_day_key(time) == expected;
    }
};

bool cap_input(bool ticks) {
    ClockReads host;
    const Bar prior{31, 34, 28, 32, 9, 0};
    const Bar next{36, 36, 36, 36, 4, 60000};
    // One completed minute and one new minute give two closes.
    // The first calculation sees a historical bar. Only a print
    // switches the second calculation to the live path (rule 21f).
    const bool delivered = host.stream_begin(&prior, 1, "1", "1")
        && (ticks ? host.stream_push_tick(TradeTick{63000, 1, 36, 4})
                        && host.stream_advance_time(120000)
                  : host.stream_push_bar(next))
        && host.stream_end(false);
    if (!delivered || host.rounds.size() != 2) {
        std::cerr << "NOT COMPARED stream: expected 2 closes, got " << host.rounds.size()
                  << ' ' << host.last_error() << '\n';
        return false;
    }
    const auto& first = host.rounds.front();
    const auto& last = host.rounds.back();
    if (first.stream_warmup || !first.stream_idle || last.stream_warmup || last.stream_idle == ticks) {
        std::cerr << "FAIL stream: expected confirmed bar followed by "
                  << (ticks ? "a live print" : "another confirmed bar") << '\n';
        return false;
    }
    return true;
}

bool ordinary_minutes() {
    ClockReads host;
    // Rule 1: with the magnifier off, seven samples still supply
    // no smaller bars. Rule 3 gives one calculation per minute.
    host.run(minutes.data(), static_cast<int>(minutes.size()), "1", "1", false, 7,
             MagnifierDistribution::COSINE);
    if (!host.last_error().empty() || host.rounds.size() != minutes.size()) {
        std::cerr << "NOT COMPARED sampling: expected " << minutes.size() << " closes, got "
                  << host.rounds.size() << ' ' << host.last_error() << '\n';
        return false;
    }
    for (const auto& round : host.rounds) {
        if (round.magnifier) {
            std::cerr << "FAIL sampling: cap saw a magnified bar\n";
            return false;
        }
    }
    return true;
}

bool retained_midnight() {
    ClockReads host;
    host.set_chart_timezone("Asia/Tokyo");
    // Nine hours east: 14:59 + 9 = 23:59, 15:00 + 9 = midnight.
    // Counting from the epoch, that is day 1 then day 2 of month 1.
    // The completed chart keeps its own day * 100 + month.
    constexpr std::int64_t boundary = 15 * 60 * 60000;
    const Bar pair[] = {{27, 29, 26, 28, 4, boundary - 60000}, {28, 32, 24, 26, 8, boundary}};
    host.run(pair, 2, "1", "1");
    if (!host.last_error().empty() || host.rounds.size() != 2) {
        std::cerr << "NOT COMPARED day boundary: expected 2 closes, got " << host.rounds.size()
                  << ' ' << host.last_error() << '\n';
        return false;
    }
    host.set_chart_timezone("UTC");
    if (!host.same_day_key(pair[0].timestamp, 101) || !host.same_day_key(pair[1].timestamp, 201)) {
        std::cerr << "FAIL day boundary: expected keys 101 and 201 after changing the host zone\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    bool ok = turn_at_open();
    ok &= reuse_after_sale();
    ok &= bids_after_low();
    ok &= split_session(true);
    ok &= split_session(false);
    ok &= cap_input(false);
    ok &= cap_input(true);
    ok &= ordinary_minutes();
    ok &= retained_midnight();
    return ok ? 0 : 1;
}
