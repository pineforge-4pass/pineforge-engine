// SPDX-License-Identifier: Apache-2.0
//
// The same replay and comparison as test_order_link_margin.cpp, on the money
// programs in tests/fixtures/order_link_margin/programs.tsv (private fixtures).
// The file holds the tables one after another: a line "#table <name>", then the
// table's header line and one line per program, tab-separated. It must hold the
// "margin" table and then the "repeated closes" table. A missing or malformed
// file fails the test.
#include "order_link_replay.hpp"
#include "recorded_compare.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#ifndef PINEFORGE_ORDER_LINK_MARGIN_FIXTURE_DIR
#error "PINEFORGE_ORDER_LINK_MARGIN_FIXTURE_DIR must name tests/fixtures/order_link_margin"
#endif

namespace {
using namespace order_link_replay;
namespace machine = pineforge::order_machine;

constexpr std::array<const char*, 2> table_names{"margin", "repeated closes"};

struct LoadedTable {
    std::string name, text;
    std::size_t lines = 0;
};

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, std::vector<LoadedTable>& tables, std::string& error) {
    std::ifstream input(path);
    if (!input) {
        error = "cannot open " + path;
        return false;
    }
    std::string line;
    std::size_t n = 0;
    while (read_line(input, line)) {
        ++n;
        const auto where = path + ":" + std::to_string(n);
        if (line.compare(0, 7, "#table ") == 0) {
            const auto name = line.substr(7);
            if (tables.size() >= table_names.size() || name != table_names[tables.size()]) {
                error = where + ": expected '#table " +
                        (tables.size() < table_names.size() ? std::string(table_names[tables.size()])
                                                            : std::string("<none>")) +
                        "', got '#table " + name + "'";
                return false;
            }
            tables.push_back({name, {}, 0});
            continue;
        }
        if (tables.empty()) {
            error = where + ": expected '#table <name>' before the first table line";
            return false;
        }
        if (line.empty() || line.front() == '#') {
            error = where + ": expected a table line, got an empty or comment line";
            return false;
        }
        tables.back().text += line + "\n";
        ++tables.back().lines;
    }
    if (input.bad() || !input.eof()) {
        error = "read error in " + path;
        return false;
    }
    if (tables.size() != table_names.size()) {
        error = path + ": expected " + std::to_string(table_names.size()) + " tables, got " +
                std::to_string(tables.size());
        return false;
    }
    for (const auto& t : tables) {
        if (t.lines < 2) {
            error = path + ": table '" + t.name + "' needs a header line and at least one program";
            return false;
        }
    }
    return true;
}

constexpr int closes = 10;
constexpr std::array<int, 8> equity_bars{0, 1, 2, 3, 4, 5, 6, 9};

struct MoneyProgram : AccountProgram {
    std::optional<double> last_open;
    order_words::MoneySettings money;
    std::map<order_words::Moment, Calls> schedule;
    order_words::UnitScale scale{quantity_step};

    std::string trade_units(double quantity) const {
        // Keep a nonfinite result visible to the comparison. Rounding it
        // to a whole step could turn it into an ordinary position.
        if (!std::isfinite(quantity)) return value(quantity);
        return scale.units(std::llround(std::abs(quantity) / quantity_step));
    }

    void calls(const std::string& text) {
        Reader reader{};
        const auto prices = [&](Call& call, const std::string& spec) {
            const order_words::Levels levels(spec, price_tick, call.kind == Kind::Exit);
            call.limit = levels.limit;
            call.stop = levels.stop;
            call.profit = levels.profit;
            call.loss = levels.loss;
            call.trail_price = levels.trail_price;
            call.trail_points = levels.trail_points;
            call.offset = levels.offset;
        };
        order_words::read_calls(text, closes, money.expected.calculations,
            [&](order_words::Moment at, const std::string& name, const std::string& word) {
                schedule[at].push_back(reader.parse(word, name, prices, true));
            });
    }

    // The link chooses the nearer extreme using the chart quotes, but
    // trades on ticks. The first-extreme column already includes the
    // raw chart's decision. If the printed ticks give the opposite path,
    // move only within their rounding cells, keeping all four ticks.
    void first_extreme(Bar& b, char first) const {
        const bool low = first == 'L' || first == 'l';
        const auto low_first = [&] { return b.open - b.low <= b.high - b.open; };
        if (low_first() == low || b.high == b.low) return;
        // Even if the close pins one extreme, three shifts must be
        // enough to reverse a one-tick difference in the two distances.
        const double shift = (low ? -0.4 : 0.4) * price_tick;
        const auto original = b;
        b.open += shift;
        b.high = std::max({b.high - shift, b.open, b.close});
        b.low = std::min({b.low - shift, b.open, b.close});
        const auto tick_at = [&](double q) { return std::floor(q / price_tick + 0.5); };
        if (low_first() != low || tick_at(b.open) != tick_at(original.open) ||
            tick_at(b.high) != tick_at(original.high) || tick_at(b.low) != tick_at(original.low))
            throw NotPlayed("expected first extreme " + std::string(1, first) +
                            " on the quoted ticks, got " + (low_first() ? "L" : "H"));
    }

    explicit MoneyProgram(const Words& row) {
        if (account(row[3]).size() != 8) invalid("eight account fields", row[3]);
        scale = order_words::UnitScale(quantity_step);
        config.pyramiding = number<int>(row[4]);
        if (row[5] != "yes" && row[5] != "no") invalid("yes or no", row[5]);
        config.process_orders_on_close = row[5] == "yes";
        if (row.size() >= 22) money.read(row, closes);
        config.close_entries_rule_any = money.any;
        config.calc_on_order_fills = money.after_fills;
        config.backtest_fill_limits_assumption = money.through;
        before(row[6], row[7]);
        calls(row[9]);
        const auto chart = words(row[8]);
        if (chart.size() < closes) recording_fault("the chart lacks bars", row[8]);
        if (chart.size() != closes + 1) invalid("ten bars and the next open", row[8]);
        if (row[15].size() < closes - 1)
            recording_fault("the program lacks a first extreme after the first bar", row[15]);
        if (row[15].size() != closes - 1 || row[15].find_first_not_of("LlHh") != std::string::npos)
            invalid("first extreme for each bar after the first", row[15]);
        for (int i = 0; i < closes; ++i) {
            const auto fields = split(chart[i], ',');
            if (fields.size() != 4) invalid("open,high,low,close", chart[i]);
            const auto quote = [&](int j) { return number<std::int64_t>(fields[j]) * price_tick; };
            bars.push_back({quote(0), quote(1), quote(2), quote(3), 1,
                            1'735'689'600'000LL + i * interval});
            if (i) first_extreme(bars.back(), row[15][i - 1]);
        }
        if (chart.back() != "?") last_open = number<std::int64_t>(chart.back()) * price_tick;
    }
};

class MoneyPlayer final : public AccountPlayer {
    const MoneyProgram& p_;
    std::array<std::size_t, closes> ordinal_{};
    std::vector<Fill> closing_fills_;

    void calculation(std::size_t index, const Bar& bar) override {
        AccountPlayer::calculation(index, bar);
        const auto& run = source::OrderLinkTest::active(link_);
        const double units = signed_position_size();
        const double balance = current_equity() + open_profit(run.here);
        const auto k = ++ordinal_.at(index);
        if (p_.money.has_readings()) {
            const auto quantity = (units < 0 ? "-" : "") + p_.trade_units(units);
            readings.record({index, k}, quantity, balance, run.closing);
            if (run.closing && index + 1 == p_.bars.size()) closing_fills_ = fills();
        }
        if (run.closing) {
            position.at(index) = units;
            equity.at(index) = balance;
        }
    }

    const Calls& commands(std::size_t index) const override {
        static const Calls empty;
        const auto it = p_.schedule.find({index, ordinal_.at(index)});
        return it == p_.schedule.end() ? empty : it->second;
    }

public:
    explicit MoneyPlayer(const MoneyProgram& p) : AccountPlayer(p), p_(p) {
        ordinal_.front() = p.money.first - 1;
    }
    std::array<double, closes> position{}, equity{};
    order_words::MoneyReadings readings;

    std::vector<Fill> recorded_fills() const {
        return p_.money.has_readings() ? closing_fills_ : fills();
    }

    void play() {
        Player::play();
        if (!p_.last_open) return;
        // Only the next open is given. Even a flat extra bar would
        // deliver more looks and could trade a second margin call.
        auto& active = source::OrderLinkTest::active(link_);
        active.bar.index = closes;
        active.bar.time_ms = p_.bars.back().timestamp + interval;
        link_.open(*p_.last_open, [](const source::OrderLink::Piece&, bool) {});
        link_.end();
    }
};

template<std::size_t N>
std::array<double, N> readings(const std::string& text, const std::string& field) {
    const auto cells = split(text, ',');
    if (cells.size() < N) recording_fault("the program lacks " + field + " values", text);
    if (cells.size() != N) invalid(std::to_string(N) + " " + field + " values", text);
    std::array<double, N> result{};
    std::transform(cells.begin(), cells.end(), result.begin(), signed_number);
    return result;
}

struct RecordedTrade {
    std::string text;
    double units;
    machine::Steps entry, exit;
    std::optional<std::pair<double, double>> excursions;
};

RecordedTrade read_trade(const std::string& text) {
    const auto parts = split(text, ':');
    const auto trade = split(parts.front(), '@');
    const auto prices = split(trade.back(), '>');
    const auto figures = split(parts.back(), '/');
    if (parts.size() != 2 || trade.size() != 2 || prices.size() != 2 || figures.size() != 2)
        invalid("units@entry>exit:run-up/drawdown", text);
    RecordedTrade result{text, number<double>(trade[0]), number<machine::Steps>(prices[0]),
                         number<machine::Steps>(prices[1]), std::nullopt};
    if (parts[1] != "?/?")
        result.excursions.emplace(number<double>(figures[0]), signed_number(figures[1]));
    return result;
}

Difference trade_difference(const MoneyProgram& p, const MoneyPlayer& host,
                            const std::vector<RecordedTrade>& trades) {
    const auto count = host.closed_trade_count();
    if (trades.size() != count)
        return {"closed trades", std::to_string(trades.size()), std::to_string(count)};
    const auto equal = [](double expected, double actual) {
        return std::abs(expected - actual) <= std::max(0.6e-6, 1.2e-7 * std::abs(expected));
    };
    for (std::size_t i = 0; i < count; ++i) {
        const auto& want = trades[i];
        const auto got = host.closed_trade(i);
        const auto size = p.trade_units(got.qty);
        const auto entry = std::round(got.entry_price / p.price_tick);
        const auto exit = std::round(got.exit_price / p.price_tick);
        // The host stores drawdown as a magnitude; the table signs it.
        const auto drawdown = -got.max_drawdown;
        if (order_words::same_units(want.units, size) && want.entry == entry && want.exit == exit &&
            (!want.excursions || (equal(want.excursions->first, got.max_runup) &&
                                  equal(want.excursions->second, drawdown)))) continue;
        return {"trade[" + std::to_string(i) + "]", want.text,
                size + "@" + value(entry) + ">" + value(exit) + ":" +
                value(got.max_runup) + "/" + value(drawdown)};
    }
    return {};
}

struct Recording {
    std::vector<Fill> fills;
    std::array<double, closes> position;
    std::optional<std::array<double, equity_bars.size()>> equity;
    std::optional<std::vector<RecordedTrade>> trades;
};

Difference compare(const MoneyProgram& p, MoneyPlayer& host, const Recording& expected,
                   trade_print::Row& print) {
    const auto actual = host.recorded_fills();
    print.capture([&](auto& out) {
        out.played.fills = print_fills(actual);
        out.played.position(host);
        out.played.closed(host);
        Words positions;
        for (double units : host.position) positions.push_back(trade_print::number(units));
        out.played.closes = order_words::join(positions, ",");
    });
    auto diff = first_fill(expected.fills, actual);
    if (!diff.column.empty()) return diff;
    const auto& readings = p.money.expected;
    if (readings.calculations != host.readings.calculations)
        return {"calculations", order_words::join(readings.calculations),
                order_words::join(host.readings.calculations)};
    if (!readings.equity.empty() && readings.equity != host.readings.equity)
        return {"equity at close", order_words::join(readings.equity, ","),
                order_words::join(host.readings.equity, ",")};
    for (int bar = 0; bar < closes; ++bar) {
        const auto want = expected.position[bar], got = host.position[bar];
        if (!(std::abs(want - got) < 1e-9))
            return {"position at close[" + std::to_string(bar) + "]", value(want), value(got)};
    }
    for (std::size_t i = 0; expected.equity && i < equity_bars.size(); ++i) {
        const auto bar = equity_bars[i];
        const auto want = (*expected.equity)[i], got = host.equity[bar];
        const auto close = p.bars[bar].close;
        // Float noise inside the money allowance: account-level money, so
        // the units are the equity's worth at that bar's close.
        if (!(std::abs(want - got) <= machine::money_allowance(
                  p.price_tick, std::abs(want) / (close * p.point_value), p.point_value))) {
            std::ostringstream expected_text, played;
            expected_text << std::setprecision(17) << want;
            played << std::setprecision(17) << got;
            return {"equity at close[" + std::to_string(bar) + "]", expected_text.str(), played.str()};
        }
    }
    if (!expected.trades) return {};
    return trade_difference(p, host, *expected.trades);
}

struct Money {
    using Host = MoneyPlayer;
    static constexpr auto test = "test_order_link_margin_private";
    static constexpr bool has_close_rule = false;
    static constexpr Header header{order_words::money_header, "trades", nullptr, order_words::money_columns};

    static MoneyProgram program(const Words& row) { return MoneyProgram(row); }
    static void print_recording(trade_print::Record& out, const MoneyProgram& p, const Words& row,
                                const Recording& expected) {
        out.recorded.fills = print_fills(expected.fills);
        out.recorded.closes = row[11];
        out.tick = p.price_tick;
        if (!expected.trades) return;
        out.recorded.trades.emplace();
        for (const auto& t : *expected.trades)
            out.recorded.trades->push_back({{}, {}, t.entry * p.price_tick, t.exit * p.price_tick, t.units});
    }

    static Recording recording(const MoneyProgram& p, const Words& row) {
        const auto bars = closes + (p.last_open && !p.money.has_readings());
        auto fills = read_fills(row[10], bars);
        const auto calls = std::count_if(fills.begin(), fills.end(),
                                         [](const Fill& f) { return f.name == "Margin"; });
        if (row[12] != "-" && calls != number<int>(row[12]))
            recording_fault("the fills show " + std::to_string(calls) + " margin calls", row[12]);
        Recording result{std::move(fills), readings<closes>(row[11], "position"), {}, {}};
        if (!p.money.has_readings() && row[17] != "-")
            result.equity = readings<equity_bars.size()>(row[17], "equity");
        if (row.size() == 19 || row.size() == 23) {
            result.trades.emplace();
            for (const auto& trade : words(row.back())) result.trades->push_back(read_trade(trade));
        }
        return result;
    }
};

// The first program that holds a lot before its first bar sells it at the
// next open. Check that the run finishes independently of the comparison
// with the expected fills and balances.
bool carried_lot_closes_at_open(const std::string& text) {
    std::istringstream input(text);
    std::string line;
    read_line(input, line);
    while (read_line(input, line)) {
        const auto row = split(line, '\t');
        if (row.size() < 8 || row[7] == "-") continue;
        const auto label = identity(row);
        try {
            if (row.size() < split(Money::header.required, '\t').size())
                recording_fault("the money program lacks columns", label);
            const MoneyProgram program(row);
            try {
                MoneyPlayer host(program);
                host.play();
                if (host.last_run_status() == 0 && host.last_error().empty()) return true;
                std::cout << "FAIL " << label << ": expected status 0, error ''; got "
                          << host.last_run_status() << ", '" << host.last_error() << "'\n";
            } catch (const std::exception& error) {
                std::cout << "FAIL " << label << ": expected a completed replay, got " << error.what() << '\n';
            }
        } catch (const order_words::InvalidRecording& error) {
            std::cout << "NOT COMPARED " << label << " not played: " << error.what() << '\n';
        } catch (const std::exception& error) {
            std::cout << "FAIL " << label << ": " << error.what() << '\n';
        }
        return false;
    }
    std::cout << "NOT COMPARED expected a program that holds a lot before its first bar, got none\n";
    return false;
}

// The first program sells at the high and buys back at the last open.
// With no fees, its best gain is the fall to the lowest low.
bool money_readings(const std::string& text) {
    std::istringstream sample(text);
    std::string header, row;
    read_line(sample, header);
    read_line(sample, row);
    const auto fields = split(row, '\t');
    const auto fills = read_fills(fields.at(10), closes + 1);
    const auto& sale = fills.at(0);
    const auto& cover = fills.at(1);
    const MoneyProgram p(fields);
    const auto low = std::min_element(p.bars.begin() + sale.bar, p.bars.end(),
                                      [](const Bar& a, const Bar& b) { return a.low < b.low; });
    const auto gain = -sale.units * (sale.ticks * p.price_tick - low->low);
    const auto trade = value(-sale.units) + "@" + value(sale.ticks) + ">" + value(cover.ticks)
                     + ":" + value(gain) + "/0";
    std::istringstream with_trades(header + "\ttrades\n" + row + "\t" + trade + "\n");
    std::istringstream without_equity(header + "\n" + row.substr(0, row.rfind('\t')) + "\t-\n");
    const bool trades = table<Money>(with_trades, "closed trades", true);
    const bool positions = table<Money>(without_equity, "fills and positions", true);
    return trades && positions;
}
} // namespace

int main() {
    const std::string path = std::string(PINEFORGE_ORDER_LINK_MARGIN_FIXTURE_DIR) + "/programs.tsv";
    std::vector<LoadedTable> tables;
    std::string error;
    if (!load(path, tables, error)) {
        std::cout << "FAIL " << error << '\n';
        return 1;
    }
    const bool carried = carried_lot_closes_at_open(tables.front().text);
    const bool readings = money_readings(tables.front().text);
    bool good = true;
    const auto output = trade_print::output();
    for (const auto& data : tables) {
        std::istringstream input(data.text);
        if (!table<Money>(input, data.name, true, output)) good = false;
    }
    return carried && readings && good ? 0 : 1;
}
