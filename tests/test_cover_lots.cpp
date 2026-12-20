// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;

double price(int bar) { return 41 + bar % 7; }

struct Lot {
    std::string name;
    double units;
    int bar;
};

struct Sale {
    Lot lot;
    int bar;
};

// Both paths start with the same unfilled limit. The reference removes it
// explicitly before sending the order that should take its place.
using Replace = void (*)(Host&, const std::string&, double);

void replace(Host& host, const std::string& name, double units) {
    host.strategy_order(name, true, units);
}

void withdraw_then_buy(Host& host, const std::string& name, double units) {
    host.strategy_cancel(name);
    host.strategy_order(name, true, units);
}

struct Step {
    std::vector<Lot> held;
    std::size_t closed;
    std::function<void(Host&, Replace)> calls;
};

// Each step describes the book at the next open independently of the
// script's readings. A close with no matching lot has nothing to spend.
struct Plan {
    std::vector<Step> steps;
    std::vector<Lot> held;
    std::vector<Sale> closed;

    void send(std::function<void(Host&, Replace)> calls) {
        steps.push_back({held, closed.size(), std::move(calls)});
    }

    void buy(const std::string& name, double units) {
        held.push_back({name, units, static_cast<int>(steps.size())});
    }

    void sell(const std::string& name) {
        send([name](Host& h, Replace) { h.strategy_close(name); });
        auto lot = std::find_if(held.begin(), held.end(),
                                [&](const Lot& item) { return item.name == name; });
        if (lot != held.end()) {
            closed.push_back({*lot, static_cast<int>(steps.size())});
            held.erase(lot);
        }
    }
};

struct Script final : Host {
    const Plan& plan;
    Replace replacement;
    std::string problem;

    Script(const Plan& plan, Replace replacement) : plan(plan), replacement(replacement) {
        source::PineStrategyConfig config;
        config.pyramiding = static_cast<int>(plan.steps.size());
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:shuttle");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_broker_state_hash_recording(true);
    }

    void on_source_bar(const Bar& bar) override {
        if (!problem.empty()) return;
        const int index = pine_bar_index();
        const auto& step = plan.steps.at(index);
        const auto lots = native_open_lots(bar.close);
        const auto at = "bar " + std::to_string(index) + ": ";
        if (lots.size() != step.held.size() || closed_trade_count() != step.closed) {
            problem = at + "NOT COMPARED lots " + std::to_string(lots.size()) + "/"
                    + std::to_string(step.held.size()) + ", trades "
                    + std::to_string(closed_trade_count()) + "/" + std::to_string(step.closed);
            return;
        }
        double total = 0;
        for (std::size_t i = 0; i < lots.size(); ++i) {
            const auto& want = step.held[i];
            const auto& got = lots[i];
            total += want.units;
            if (got.entry_label != want.name || got.signed_units != want.units
                || got.entry_bar_index != want.bar || got.entry_price != price(want.bar)) {
                problem = at + "expected " + want.name + " from bar " + std::to_string(want.bar)
                        + ", got " + got.entry_label + " from bar " + std::to_string(got.entry_bar_index);
                return;
            }
        }
        if (live_position_size() != total)
            problem = at + "position " + std::to_string(live_position_size()) + "/" + std::to_string(total);
        step.calls(*this, replacement);
    }
};

struct Report {
    ReportC data{};
    ~Report() { BacktestEngine::free_report(&data); }
};

std::vector<std::uint64_t> play(const Plan& plan, Replace replacement) {
    Script script(plan, replacement);
    const int count = static_cast<int>(plan.steps.size());
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double p = price(i);
        bars.push_back({p, p + 1, p - 1, p, 1, (i + 1) * 60'000LL});
    }
    script.run(bars.data(), count, "1", "1");
    if (!script.problem.empty()) throw std::runtime_error(script.problem);
    if (script.last_run_status() || !script.last_error().empty() || script.script_bars_processed() != count)
        throw std::runtime_error("NOT COMPARED status " + std::to_string(script.last_run_status())
            + "/0, error '" + script.last_error() + "'/'', bars "
            + std::to_string(script.script_bars_processed()) + "/" + std::to_string(count));
    if (script.closed_trade_count() != plan.closed.size() || script.pending_order_count() != 0)
        throw std::runtime_error("NOT COMPARED trades " + std::to_string(script.closed_trade_count())
            + "/" + std::to_string(plan.closed.size()) + ", pending "
            + std::to_string(script.pending_order_count()) + "/0");
    for (std::size_t i = 0; i < plan.closed.size(); ++i) {
        const auto& sale = plan.closed[i];
        const auto& lot = sale.lot;
        const auto trade = script.closed_trade(i);
        if (!trade.is_long || trade.open_at_end || trade.entry_id != lot.name
            || trade.exit_id != "Close entry(s) order " + lot.name || trade.qty != lot.units
            || trade.entry_bar_index != lot.bar || trade.entry_price != price(lot.bar)
            || trade.exit_bar_index != sale.bar || trade.exit_price != price(sale.bar))
            throw std::runtime_error("expected close of " + lot.name + " on bar "
                + std::to_string(sale.bar) + ", got " + trade.entry_id + " on bar "
                + std::to_string(trade.exit_bar_index));
    }
    Report report;
    script.fill_report(&report.data);
    const auto* hashes = report.data.broker_state_hash;
    if (!hashes || report.data.broker_state_hash_len != count)
        throw std::runtime_error("NOT COMPARED broker samples "
            + std::to_string(hashes ? report.data.broker_state_hash_len : 0) + "/" + std::to_string(count));
    if (hashes[count - 1] != script.broker_state_hash())
        throw std::runtime_error("last report hash differs from final broker hash");
    return {hashes, hashes + count};
}

void compare(Plan& plan) {
    plan.send([](Host&, Replace) {});
    const auto expected = play(plan, withdraw_then_buy);
    const auto actual = play(plan, replace);
    const auto mismatch = std::mismatch(actual.begin(), actual.end(), expected.begin());
    if (mismatch.first != actual.end())
        throw std::runtime_error("broker hash at bar " + std::to_string(mismatch.first - actual.begin())
            + ": " + std::to_string(*mismatch.first) + "/" + std::to_string(*mismatch.second));
}

void identity() {
    Plan plan;
    plan.send([](Host& h, Replace) {
        h.strategy_order("early", true, 1, 29);
        h.strategy_cancel("early");
        h.strategy_order("changed", true, 1, 29);
    });
    plan.send([](Host& h, Replace buy) {
        buy(h, "changed", 2);
        h.strategy_order("middle", true, 3);
        h.strategy_order("late", true, 1, 29);
        h.strategy_cancel("late");
        h.strategy_order("last", true, 4);
    });
    plan.buy("changed", 2);
    plan.buy("middle", 3);
    plan.buy("last", 4);
    plan.sell("last");
    plan.sell("changed");
    compare(plan);
}

void ramp() {
    Plan plan;
    for (int i = 0; i < 256; ++i) {
        const auto name = "thread" + std::to_string(i);
        plan.send([name](Host& h, Replace) { h.strategy_entry(name, true); });
        plan.buy(name, 1);
    }
    plan.send([](Host&, Replace) {});
    play(plan, replace);
}

void series(unsigned seed, int pairs, int history) {
    Plan plan;
    plan.send([history](Host& h, Replace) {
        // A waiting exit introduces the name before any fill. Retire the
        // order and its exit together, leaving no live lots or orders.
        for (int i = 0; i < history; ++i) {
            const auto name = "past" + std::to_string(i);
            h.strategy_order(name, true, 1, 29);
            h.strategy_exit("guard", name, 60, 20);
            h.strategy_cancel_all();
        }
    });
    std::minstd_rand draw(seed);
    const auto name = [](unsigned i) { return "thread" + std::to_string(i); };
    const auto pick = [&] { return name(draw() % 4); };
    for (int i = 0; i < pairs; ++i) {
        const auto direct = pick();
        plan.sell(direct);
        plan.send([direct](Host& h, Replace) { h.strategy_order(direct, true, 1); });
        plan.buy(direct, 1);
        const auto changed = pick();
        plan.sell(changed);
        plan.send([changed](Host& h, Replace) {
            h.strategy_order(changed, true, 2, 29);
            h.strategy_order("spare", true, 1, 28);
        });
        plan.send([changed](Host& h, Replace buy) {
            h.strategy_cancel("spare");
            buy(h, changed, 1);
        });
        plan.buy(changed, 1);
        plan.sell(pick());
    }
    for (unsigned i = 0; i < 4; ++i) plan.sell(name(i));
    if (!plan.held.empty() || plan.closed.size() != static_cast<std::size_t>(2 * pairs))
        throw std::runtime_error("NOT COMPARED expected book has " + std::to_string(plan.held.size())
            + "/0 lots and " + std::to_string(plan.closed.size()) + "/" + std::to_string(2 * pairs)
            + " closes");
    compare(plan);
}

void randomized_case() {
    series(427, 9, 0);
}

void randomized_release() {
    for (int i = 0; i < 64; ++i) {
        try {
            series(3 + 2 * i, 6 + i % 7, 8 + 3 * i);
        } catch (const std::exception& error) {
            throw std::runtime_error("seed " + std::to_string(3 + 2 * i) + ": " + error.what());
        }
    }
}

void sparse_long_release() {
    series(4353, 128, 4096);
}

bool check(const char* name, void (*run)()) {
    try {
        run();
        std::cout << "PASS " << name << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        return false;
    }
}
} // namespace

int main() {
    bool ok = check("identity", identity);
    ok &= check("ramp", ramp);
    ok &= check("fixed sequence", randomized_case);
    ok &= check("varied histories", randomized_release);
    ok &= check("sparse history", sparse_long_release);
    return ok ? 0 : 1;
}
