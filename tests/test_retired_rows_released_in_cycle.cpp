#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr int rounds = 12;

struct Case {
    const char* name;
    bool grouped;
    bool keep_first;

    std::string entry(int i) const {
        return keep_first ? "base" : grouped ? "add-" + std::to_string(i) : "add";
    }
    std::string exit(int i) const { return keep_first ? "pair" : "out-" + std::to_string(i); }
};

struct Sample {
    std::uint64_t retired;
    std::size_t members;
    double units;
};

Sample sample(const source::OrderLink& link, double units) {
    Sample result{0, 0, units};
    // The standing view omits dormant and exhausted legs. Count the
    // storage they occupy on the lot as well as the working pair.
    for (const auto& lot : source::OrderLinkTest::active(link).machine.lots()) {
        for (const auto& exit : lot.exits) {
            for (const auto& leg : exit.work) {
                ++result.members;
                if (exit.asleep || !leg.steps) ++result.retired;
            }
        }
    }
    return result;
}

class Host final : public source::PineStrategyHost {
public:
    explicit Host(Case c) : c_(c) {
        source::PineStrategyConfig config;
        config.pyramiding = rounds + 1;
        config.close_entries_rule_any = !c.grouped;
        config.initial_capital = 100000;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("base", true, na, na, rounds + 1);
            return;
        }
        const int i = (bar - 1) / 3;
        if (bar % 3 == 1) {
            if (i) samples.push_back(sample(link_, live_position_size()));
            if (i < rounds) strategy_entry(c_.entry(i), true, na, na, 1);
        } else if (bar % 3 == 2) {
            strategy_exit(c_.exit(i), c_.entry(i), na, na, na, na, na, 100, "", na,
                          c_.grouped ? "group" : "", 5, 5);
            if (pyramid_entries_.empty()) return;
            const auto& add = pyramid_entries_.back();
            bool profit = false, loss = false;
            const auto& run = source::OrderLinkTest::active(link_);
            for (const auto& lot : run.machine.lots()) {
                const auto owner = run.held.find(lot.number);
                if (owner == run.held.end() || !owner->second.opening
                    || owner->second.opening != add.entry_incarnation || lot.id != c_.entry(i)) continue;
                for (const auto& exit : lot.exits) {
                    if (exit.asleep || exit.terms.key != c_.exit(i)
                        || exit.terms.group.name != (c_.grouped ? "group" : "")) continue;
                    for (const auto& leg : exit.work) {
                        if (!leg.steps) continue;
                        profit |= leg.kind == order_machine::Price::Limit && leg.level == 105;
                        loss |= leg.kind == order_machine::Price::Stop && leg.level == 95;
                    }
                }
            }
            if (profit && loss && add.entry_bar_index == bar && add.entry_id == c_.entry(i)
                && add.price == 100 && add.qty == 1) ++armed;
        }
    }

    int armed = 0;
    std::vector<Sample> samples;

private:
    Case c_;
};

// Prices and units are derived: each one-unit add opens at 100. Only its
// profit at 105 is crossed, never its stop at 95 or the base's 107 and 97.
// FIFO books a unit of the older base; ANY books the add's own unit.
bool check(Case c) {
    std::vector<Bar> bars;
    for (int i = 0; i <= 3 * rounds + 1; ++i) {
        const double price = i <= 1 ? 102 : 100;
        const double high = i > 1 && i % 3 == 0 ? 106 : price;
        bars.push_back({price, high, price, price, 100, (i + 1) * 60000LL});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    const int reports = rounds + 1 + (c.grouped ? rounds : 0);
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.armed != rounds
        || host.trade_count() != rounds || host.report_trade_count() != reports
        || host.samples.size() != rounds) {
        std::printf("NOT COMPARED %s: status %d/0 error '%s'/'' armed %d/%d trades %d/%d "
                    "reports %d/%d samples %zu/%d\n",
                    c.name, host.last_run_status(), host.last_error().c_str(), host.armed, rounds,
                    host.trade_count(), rounds, host.report_trade_count(), reports, host.samples.size(), rounds);
        return false;
    }
    bool trades = true, storage = true;
    for (int i = rounds; i < reports; ++i) {
        const auto got = host.get_report_trade(i);
        const int add = i - rounds - 1;
        const auto entry = add < 0 ? "base" : c.entry(add);
        const int opened = add < 0 ? 1 : 3 * add + 2;
        const double price = add < 0 ? 102 : 100;
        const double units = c.grouped ? 1 : rounds + 1;
        if (!got.open_at_end || !got.is_long || got.entry_id != entry || got.entry_bar_index != opened
            || got.entry_price != price || got.qty != units) {
            std::printf("FAIL %s open %s %d@%g qty %g; expected %s %d@%g qty %g\n", c.name,
                        got.entry_id.c_str(), got.entry_bar_index, got.entry_price, got.qty,
                        entry.c_str(), opened, price, units);
            trades = false;
        }
    }
    for (int i = 0; i < rounds; ++i) {
        const auto& got = host.get_trade(i);
        const auto& at = host.samples[i];
        const auto entry = c.grouped ? "base" : c.entry(i);
        const int opened = c.grouped ? 1 : 3 * i + 2;
        const double price = c.grouped ? 102 : 100;
        if (!got.is_long || got.open_at_end || !got.exit_from_bracket
            || got.entry_id != entry || got.exit_id != c.exit(i)
            || got.entry_bar_index != opened || got.exit_bar_index != 3 * i + 3
            || got.entry_price != price || got.exit_price != 105 || got.qty != 1
            || at.units != rounds + 1) {
            std::printf("FAIL %s round %d: %s %d@%g -> %s %d@%g qty %g held %g; "
                        "expected %s %d@%g -> %s %d@105 qty 1 held %d\n", c.name, i,
                        got.entry_id.c_str(), got.entry_bar_index, got.entry_price,
                        got.exit_id.c_str(), got.exit_bar_index, got.exit_price, got.qty, at.units,
                        entry.c_str(), opened, price, c.exit(i).c_str(), 3 * i + 3, rounds + 1);
            trades = false;
        }
        // Each older live leg can still ask for its first later reissue at
        // a different stop. No further reissue or parked member is needed.
        const std::size_t live = c.keep_first ? 2 : 0;
        if (at.retired > live || at.members != live + at.retired) {
            std::printf("FAIL %s round %d: retired %llu (bound %zu) members %zu (live %zu)\n", c.name, i,
                        static_cast<unsigned long long>(at.retired), live, at.members, live);
            storage = false;
        }
    }
    std::printf("%s trades %s, storage %s\n", c.name, trades ? "PASS" : "FAIL",
                storage ? "PASS" : "FAIL");
    return trades && storage;
}

// Changing only the stop leaves the first limit ahead of every replacement.
// The final high crosses that original limit, derived from 100 + 5 ticks.
class Reprice final : public source::PineStrategyHost {
public:
    Reprice() {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        config.calc_on_order_fills = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("lot", true, na, na, 1);
        if (bar < 2 || bar > rounds + 2) return;
        if (bar > 2) samples.push_back(sample(link_, live_position_size()));
        if (bar <= rounds + 1)
            strategy_exit("pair", "lot", na, na, na, na, na, 100, "", na, "", 5, 5 + bar);
    }
    std::vector<Sample> samples;
};

bool check_repricing() {
    std::vector<Bar> bars;
    for (int i = 0; i <= rounds + 3; ++i)
        bars.push_back({100, i == rounds + 3 ? 106.0 : 100.0, 100, 100, 100, (i + 1) * 60000LL});
    Reprice host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.trade_count() != 1
        || host.samples.size() != rounds) {
        std::printf("NOT COMPARED reprice: status %d/0 error '%s'/'' trades %d/1 samples %zu/%d\n",
                    host.last_run_status(), host.last_error().c_str(), host.trade_count(),
                    host.samples.size(), rounds);
        return false;
    }
    const auto& trade = host.get_trade(0);
    const bool trades = trade.entry_id == "lot" && trade.entry_bar_index == 1
        && trade.entry_price == 100 && trade.qty == 1 && trade.is_long
        && trade.exit_id == "pair" && trade.exit_bar_index == rounds + 3 && trade.exit_price == 105;
    bool storage = true;
    for (const auto& at : host.samples) {
        if (at.retired != 0 || at.members != 2 || at.units != 1) {
            std::printf("FAIL reprice: retired %llu/0 members %zu/2 held %g/1\n",
                        static_cast<unsigned long long>(at.retired), at.members, at.units);
            storage = false;
        }
    }
    std::printf("reprice trades %s, storage %s\n", trades ? "PASS" : "FAIL", storage ? "PASS" : "FAIL");
    return trades && storage;
}
} // namespace

int main() {
    bool ok = check({"fresh", false, false});
    ok &= check({"fresh OCA", true, false});
    ok &= check({"older live bracket", false, true});
    ok &= check_repricing();
    return ok ? 0 : 1;
}
