// SPDX-License-Identifier: Apache-2.0
// Bars without a fill share one mark of the book. Every point made with it is the one
// that the book's own answers give at that close, to the last bit, and moves the run's
// extremes as the rule itself does.
#include <pineforge/engine.hpp>
#include <pineforge/metrics_fold.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <limits>

namespace {

using namespace pineforge;

constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// Any value that isn't a number is as good as another.
bool same(double left, double right) {
    return std::memcmp(&left, &right, sizeof left) == 0 || (std::isnan(left) && std::isnan(right));
}

// The same numbers on every machine.
struct Numbers {
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;

    double share() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<double>(state >> 11) * 0x1p-53;
    }
    double one_of(std::initializer_list<double> values) {
        return values.begin()[static_cast<std::size_t>(share() * static_cast<double>(values.size()))];
    }
};

struct Book final : BacktestEngine {
    Book() : BacktestEngine(NativeConsumerBindTag{}) {}
    void on_bar(const Bar&) override {}

    // The book's own answers, one after the other.
    ClosingValue asked(double price, bool fee_when_paid, double rate) const {
        const double open = open_profit_at(position_mark(price), rate);
        return {open, reported_equity(open, fee_when_paid)};
    }

    void draw(Numbers& numbers) {
        const double side = numbers.share();
        position_side_ = side < 0.2 ? PositionSide::FLAT
            : side < 0.6 ? PositionSide::LONG : PositionSide::SHORT;
        const bool held = position_side_ != PositionSide::FLAT;
        position_entry_price_ = held ? 0.01 + 200 * numbers.share() : 0.0;
        // A cut can leave units below zero.
        position_qty_ = held ? numbers.one_of({0.1, 3, 250000, -0.7}) : 0.0;
        if (held) position_qty_ *= 1 + numbers.share();
        open_entry_fee_total_ = held ? numbers.one_of({0, 3.7}) : 0.0;
        account_currency_fx_ = numbers.one_of({1, 0.031415, 1.75});
        initial_capital_ = numbers.one_of({0.125, 1000, 1e7});
        net_profit_sum_ = 400 * numbers.share() - 200;
        syminfo_.mintick = numbers.one_of({0, 0.01, 0.25, 0.00001});
        syminfo_.pointvalue = numbers.one_of({1, 50, 0.1});
    }

    bool mark(Numbers& numbers) {
        using namespace order_machine;
        const Terms terms{1000, 1, 1, 1, Terms::PerOrder, 0.015625};
        Account on_ticks(Market{0.1, 0.25}, terms), as_printed(Market{0.1, 0}, terms);
        // The tick of 0.25 is one price unit, two or fifty. A price goes to its unit first.
        static const Machine one({0.1, 0.25, 0, 0, 0.25}), two({0.1, 0.25, 0, 0, 0.125}),
            fifty({0.1, 0.25, 0, 0, 0.005});
        struct Run {
            Account* account;
            const Machine* machine;
        };
        for (const auto [account, machine] : {Run{nullptr, nullptr}, Run{&on_ticks, &one}, Run{&on_ticks, &two},
                                              Run{&on_ticks, &fifty}, Run{&as_printed, &two}}) {
            if (account) bind_trade_account(*account, *machine);
            draw(numbers);
            // The largest have more ticks than a price can be put on twice alike.
            const double near = position_entry_price_ * (0.5 + numbers.share());
            const int doublings = 20 + static_cast<int>(45 * numbers.share());
            const double large = std::ldexp(1 + numbers.share(), doublings);
            for (double price : {near, large, -near, position_entry_price_, 101.365, 0.0, kInfinity, kNan}) {
                for (bool fee_when_paid : {false, true}) {
                    const auto wanted = asked(price, fee_when_paid, account_currency_fx_);
                    const auto got = closing_mark(fee_when_paid, account_currency_fx_).at(price);
                    if (same(got.open, wanted.open) && same(got.equity, wanted.equity)) continue;
                    std::cerr << "FAIL: at " << price << " the mark gives " << got.open << '/' << got.equity
                              << ", the book " << wanted.open << '/' << wanted.equity << '\n';
                    return false;
                }
                current_bar_.close = price;
                const auto got = closing_value(), wanted = asked(price, false, account_currency_fx_);
                if (same(got.open, wanted.open) && same(got.equity, wanted.equity)) continue;
                std::cerr << "FAIL: the value at the close " << price << '\n';
                return false;
            }
            if (account) unbind_trade_account(*account);
        }
        return true;
    }

    bool stretch(Numbers& numbers, bool fee_when_paid) {
        constexpr std::int64_t bars = 500;
        draw(numbers);
        equity_curve_.reserve(bars);
        keep_extremes(equity_extremes(), initial_capital_, initial_capital_);
        metrics::EquityExtremes best;
        double low = initial_capital_, peak = initial_capital_;
        double price = position_entry_price_ > 0.0 ? position_entry_price_ : 100.0;
        const auto mark = closing_mark(fee_when_paid, account_currency_fx_);
        for (std::int64_t bar = 0; bar < bars; ++bar) {
            price *= 0.98 + 0.04 * numbers.share();
            const double close = numbers.share() < 0.01 ? kNan : price;
            const auto wanted = asked(close, fee_when_paid, account_currency_fx_);
            best.close(wanted.equity, low, peak);
            // The first point of a run is never one more row.
            const auto rows = equity_rows_left();
            if (rows != (bar ? equity_curve_.capacity() - equity_curve_.size() : 0)) {
                std::cerr << "FAIL: " << rows << " rows left before point " << bar << '\n';
                return false;
            }
            if (rows) {
                add_equity_row_at(bar, close, mark);
            } else {
                fold_closing_equity(wanted.equity);
                record_equity_point(bar, wanted);
            }
            const auto& point = equity_curve_.back();
            const auto seen = equity_extremes();
            if (point.time_ms != bar || !same(point.equity, wanted.equity) || !same(point.open_profit, wanted.open)
                    || !same(curve_marks().closing_equity, wanted.equity)
                    || !same(seen.runup, best.runup) || !same(seen.drawdown, best.drawdown)
                    || !same(seen.runup_pct, best.runup_pct) || !same(seen.drawdown_pct, best.drawdown_pct)
                    || !same(min_equity_, low) || !same(max_equity_, peak)) {
                std::cerr << "FAIL: point " << bar << " of a stretch isn't the one the book gives\n";
                return false;
            }
        }
        const bool held = position_side_ != PositionSide::FLAT;
        if (equity_curve_.size() != static_cast<std::size_t>(bars) || bars_in_market_ != (held ? bars : 0)) {
            std::cerr << "FAIL: " << equity_curve_.size() << " points, " << bars_in_market_
                      << " in the market\n";
            return false;
        }
        return true;
    }

    // With a table of rates only the caller knows how long one of them stands.
    bool table_of_rates() {
        equity_curve_.reserve(8);
        record_equity_point(0, {});
        account_currency_fx_timestamps_ = {0};
        if (!equity_rows_left() && equity_rows_left(true)) return true;
        std::cerr << "FAIL: rows left with a table of rates\n";
        return false;
    }
};

} // namespace

int main() {
    Numbers numbers;
    Book marked;
    for (int book = 0; book < 4000; ++book)
        if (!marked.mark(numbers)) return 1;
    for (int book = 0; book < 60; ++book) {
        Book points;
        if (!points.stretch(numbers, book % 2 != 0)) return 1;
    }
    Book rates;
    return rates.table_of_rates() ? 0 : 1;
}
