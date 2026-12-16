// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

namespace {

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double part = 3;
constexpr double limit = 44;
constexpr auto first = "Close entry(s) order strategy.close_0";
constexpr auto second = "Close entry(s) order strategy.close_1";
constexpr auto third = "Close entry(s) order strategy.close_2";
constexpr auto close_b = "Close entry(s) order B";
constexpr auto literal = "__close__B";

// The limit can rest for a bar. Only the final bar crosses it.
constexpr std::array<pineforge::Bar, 4> bars{{
    {40, 41, 39, 40, 100,  60000},
    {40, 41, 39, 40, 100, 120000},
    {40, 41, 39, 40, 100, 180000},
    {40, 50, 39, 40, 100, 240000},
}};

struct Script;

struct Sale {
    const char* id;
    const char* comment;
    double price;
};

struct Sequence {
    std::string_view name;
    std::vector<void (*)(Script&)> calls;
    std::vector<Sale> sales;
    std::vector<void (*)(Script&)> previous_bar = {};
};

struct Script final : pineforge::source::PineStrategyHost {
    explicit Script(const Sequence& input) : sequence(input) {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("B", true, none, none, 2 * part);
        if (bar == 1)
            for (auto call : sequence.previous_bar) call(*this);
        if (bar == 2) {
            held = signed_position_size();
            for (auto call : sequence.calls) call(*this);
        }
    }

    void close_at(std::uint64_t number, const char* target) {
        // Names count from zero; the host takes the written place from one.
        strategy_close(target, "cut", part, none, false, number + 1);
    }

    void sell(const char* id, const char* text) {
        strategy_order(id, false, part, limit, none, "", 0, text);
    }

    int check() {
        run(bars.data(), static_cast<int>(bars.size()));
        const int count = static_cast<int>(sequence.sales.size());
        if (last_run_status() || !last_error().empty() || held != 2 * part || trade_count() != count) {
            std::cerr << "NOT COMPARED " << sequence.name << ": status " << last_run_status()
                      << "/0, error '" << last_error() << "'/'', held " << held << "/" << 2 * part
                      << ", trades " << trade_count() << "/" << count << '\n';
            return 1;
        }
        const double left = (2 - count) * part;
        if (live_position_size() != left) {
            std::cerr << "FAIL " << sequence.name << ": position " << live_position_size()
                      << "/" << left << '\n';
            return 1;
        }
        for (int i = 0; i < count; ++i) {
            const auto& sale = sequence.sales[i];
            const auto row = get_trade(i);
            const auto id = closed_trade_exit_id(i);
            const auto text = closed_trade_exit_comment(i);
            if (row.entry_id != "B" || row.qty != part || row.exit_bar_index != 3
                || row.exit_price != sale.price || id != sale.id || row.exit_comment != sale.comment
                || text != sale.comment || !closed_trade_exit_comment_equals(i, sale.comment)
                || closed_trade_exit_comment_equals(i, close_b)) {
                std::cerr << "FAIL " << sequence.name << " trade " << i << ": entry " << row.entry_id
                          << "/B, units " << row.qty << "/" << part << ", bar " << row.exit_bar_index
                          << "/3, price " << row.exit_price << "/" << sale.price << ", id " << id
                          << "/" << sale.id << ", printed/read/expected comment " << row.exit_comment
                          << "/" << text << "/" << sale.comment << '\n';
                return 1;
            }
        }
        return 0;
    }

    const Sequence& sequence;
    double held = none;
};

void sell_first(Script& s) { s.sell(first, "first"); }
void sell_second(Script& s) { s.sell(second, "first"); }
void sell_third(Script& s) { s.sell(third, "first"); }
void repeat(Script& s) { s.sell(second, "second"); }
void member(Script& s) {
    s.strategy_order(second, false, part, 60, none, "G", 1, "first");
}
void other(Script& s) {
    s.strategy_order("U", false, part, limit, none, "G", 1, "other");
}
void close_second(Script& s) { s.close_at(1, "B"); }
void close_third(Script& s) { s.close_at(2, "B"); }
void empty_second(Script& s) { s.close_at(1, "absent"); }
void empty_first(Script& s) { s.close_at(0, "absent"); }
void cancel_second(Script& s) { s.strategy_cancel(second); }
void cancel_third(Script& s) { s.strategy_cancel(third); }
void plain_text(Script& s) { s.sell("plain", literal); }
void exit_text(Script& s) {
    s.strategy_exit("exit", "B", 48, none, none, none, none, none, literal, part);
}

constexpr Sale cut{close_b, "cut", 40};
constexpr Sale waiting{second, "first", limit};

// Recorded call order and trades, with synthetic prices and quantities.
const Sequence sequences[] = {
    {"waiting_limit", {close_third, empty_second, empty_first}, {cut, waiting}, {sell_second}},
    {"repeated_limit", {sell_second, close_second, repeat}, {{second, "second", limit}}},
    {"later_group_member", {member, close_second, other}, {cut, {"U", "other", limit}}},
    {"literal_comment", {plain_text, exit_text}, {{"plain", literal, limit}, {"exit", literal, 48}}},

    {"reverse_order", {sell_second, close_third, empty_second, empty_first}, {cut, waiting}},
    {"skipped_calls", {sell_second, close_third}, {cut, waiting}},
    {"skipped_calls", {sell_second, close_third, empty_second}, {cut, waiting}},
    {"skipped_calls", {sell_second, close_third, empty_first}, {cut, waiting}},
    {"same_name", {sell_third, close_third}, {cut}},
    {"empty_target_lot", {sell_first, close_third, empty_first}, {cut, {first, "first", limit}}},
    {"cancel_limit", {sell_second, close_third, empty_second, empty_first, cancel_second}, {cut}},
    {"cancel_close", {sell_second, close_third, empty_second, empty_first, cancel_third}, {waiting}},
};

} // namespace

int main(int argc, char** argv) {
    int selected = 0;
    int failures = 0;
    for (const auto& sequence : sequences) {
        if (argc == 2 && sequence.name != argv[1]) continue;
        ++selected;
        if (Script(sequence).check()) {
            std::cerr << "FAIL " << sequence.name << " sequence " << selected << '\n';
            ++failures;
        }
    }
    if (argc > 2 || !selected) {
        std::cerr << "NOT COMPARED: expected one known test name or no argument\n";
        return 1;
    }
    return failures != 0;
}
