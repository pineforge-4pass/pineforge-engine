#include "order_words.hpp"

#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace order_words;
using namespace pineforge::order_machine;

struct Program {
    std::string cap, on_close, before, bars, calls, fills, calculations, positions;
    std::string account, lots;
    std::string first; // the first extreme of bars 1 to 9, where the ticks cannot tell

    // The columns after the label, in the order of each header.
    Program(const std::string& limit, const std::string& at_close, const std::string& ids,
            const std::string& path, const std::string& orders, const std::string& trades,
            const std::string& counts, const std::string& held)
        : cap(limit), on_close(at_close), before(ids), bars(path), calls(orders), fills(trades),
          calculations(counts), positions(held) {}

    Program(const std::string& terms, const std::string& limit, const std::string& at_close,
            const std::string& ids, const std::string& open, const std::string& path,
            const std::string& orders, const std::string& trades, const std::string& held,
            const std::string& extremes = {})
        : Program(limit, at_close, ids, path, orders, trades, "-", held) {
        account = terms;
        lots = open;
        first = extremes;
    }

    bool with_money() const { return !account.empty(); }
    std::size_t closes() const { return with_money() ? 10 : 9; }
};

const Program programs[] = {
// Recorded on TradingView in December 2026. All prices of a program have been moved by one constant.
#include "order_calculation_programs.inc"
// Programs with an account use the original prices.
#include "order_money_programs.inc"
};

std::string fixed(double value, const char* field) {
    char digits[64];
    const auto end = std::to_chars(digits, digits + sizeof digits, value, std::chars_format::fixed);
    if (end.ec != std::errc{}) invalid(field, std::to_string(value));
    return std::string(digits, end.ptr);
}

struct Setup {
    Market market{0.001, 1};
    std::optional<Account> account;
    std::size_t places = 3;
    Steps step_digits = 1;

    std::string units(Steps count) const { return amount(count * step_digits, places); }
};

Setup read_account(const std::string& text) {
    Setup setup;
    if (text.empty()) return setup;
    const auto fields = split(text, ';');
    if (fields.size() != 8) invalid("eight account fields", text);
    const auto value = [&](std::size_t index, const std::string& prefix) {
        const auto& field = fields[index];
        if (field.compare(0, prefix.size(), prefix) != 0) invalid(prefix, field);
        return field.substr(prefix.size());
    };

    Terms terms;
    terms.capital = number<double>(value(0, "capital="));
    terms.long_margin = number<double>(value(1, "long="));
    terms.short_margin = number<double>(value(2, "short="));
    const auto slippage = number<Steps>(value(3, "slippage="));
    const auto fee = split(value(4, "fee="), ' ');
    if (fee.size() != 2) invalid("fee kind and value", fields[4]);
    if (fee[0] == "percent") terms.fee_kind = Terms::Percent;
    else if (fee[0] == "order") terms.fee_kind = Terms::PerOrder;
    else if (fee[0] == "unit") terms.fee_kind = Terms::PerUnit;
    else invalid("percent, order or unit", fee[0]);
    terms.fee = number<double>(fee[1]);
    auto& market = setup.market;
    market.step = number<double>(value(5, "step="));
    market.tick = number<double>(value(6, "tick="));
    if (!market.step || !market.tick) invalid("positive step and tick", text);
    market.slippage = slippage * market.tick;
    terms.point_value = number<double>(value(7, "point="));
    setup.account.emplace(market, terms);

    // Write a step as an integer and a number of decimal places.
    auto step = fixed(market.step, "step");
    const auto dot = step.find('.');
    setup.places = dot == std::string::npos ? 0 : step.size() - dot - 1;
    if (setup.places) step.erase(dot, 1);
    setup.step_digits = number<Steps>(step);
    return setup;
}

std::string lot_id(const std::string& id) {
    if (id.empty()) invalid("lot id", id);
    if (id == "close_all") return close_key("all");
    if (id.compare(0, 10, "close_line") == 0) return close_key(id.substr(6));
    if (id.compare(0, 6, "close_") == 0) return close_key(number<std::size_t>(id.substr(6)));
    if (id.compare(0, 12, "Margin_call_") == 0) return "Margin call " + id.substr(12);
    return id;
}

Leg price(const std::string& word, std::size_t text, double tick) {
    const auto name = word.substr(0, 3);
    if (name != "lim" && name != "stp") invalid("limit or stop", word);
    const double level = number<Steps>(word.substr(3)) * tick;
    return {name == "lim" ? Price::Limit : Price::Stop, level, false, 0, text};
}

// The displayed trades spend the oldest trade first, even when the
// order took its units from a named lot. A partial cut counts too.
struct Trades {
    std::deque<Steps> open;
    std::size_t closed = 0;

    void record(const Fill& fill) {
        Steps left = fill.steps - fill.opened;
        while (left > 0) {
            auto& oldest = open.at(0);
            const auto used = std::min(left, oldest);
            left -= used;
            oldest -= used;
            if (!oldest) open.pop_front();
            ++closed;
        }
        if (fill.opened) open.push_back(fill.opened);
    }
};

struct Result {
    std::string fills, calculations, positions;
    std::vector<Account::Closed> closed = {};
};

class Player : public Host {
    using Action = std::function<void(Machine&)>;
    struct Sent {
        std::string name;
        Words kinds;
    };

    Setup& setup_;
    Machine machine_;
    std::map<std::string, std::vector<Action>> calls_;
    std::vector<Sent> sent_;
    std::size_t bar_ = 0, calculation_ = 0;
    Trades trades_;
    std::vector<Account::Closed> closed_;
    Words fills_, calculations_, positions_;

    Action read_call(const std::string& token, std::size_t cap) {
        const auto& market = setup_.market;
        if (token == "cancel_all") return [](Machine& m) { m.cancel_all(); };
        if (token.compare(0, 7, "cancel:") == 0) {
            const auto id = lot_id(token.substr(7));
            return [id](Machine& m) { m.cancel(id); };
        }
        const auto pair = split(token, '=');
        if (pair.size() != 2 || pair[0].empty() || pair[1].empty()) invalid("name=call", token);
        auto word = pair[1];
        const bool immediate = word.back() == '!';
        if (immediate) word.pop_back();
        const auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end()) invalid("call", token);

        const auto ref = sent_.size();
        const auto text = ref + 1;
        sent_.push_back({pair[0], {}});
        auto& kinds = sent_.back().kinds;
        const bool all = word == "close_all";
        if (all || (w[0] == "close" && w.size() == 4)) {
            const auto key = close_key(all ? "all" : w[3]);
            const Scope scope{all ? "" : w[1]};
            const auto size = all ? QuantityIntent::all() : wish(w[2], market.step);
            const auto from = immediate ? From::ThisPoint : From::NextPoint;
            const Call call{key, key, 3, ref, from, {}, text};
            kinds.push_back(kind(Price::Market));
            return [=](Machine& m) { m.close(call, scope, size); };
        }
        if (immediate) invalid("! only on a close", token);
        if (w[0] == "exit" && w.size() == 6) {
            const Call call{w[1], w[1], 4, ref, From::NextPoint, {}, text};
            const Scope scope{w[2] == "*" ? "" : w[2]};
            const auto size = wish(w[3], market.step);
            side_of(w[4]); // The held lot determines the side of its exit.
            std::vector<Leg> legs;
            for (const auto& term : split(w[5], '+')) {
                const auto leg = price(term, text, market.tick);
                if (!legs.empty() && (legs.size() == 2 || leg.kind == legs.front().kind))
                    invalid("one price per leg", token);
                legs.push_back(leg);
                kinds.push_back(kind(leg.kind));
            }
            return [=](Machine& m) { m.exit(call, scope, size, legs); };
        }
        const bool entry = w[0] == "entry";
        if ((!entry && w[0] != "order") || w.size() != 5) invalid("entry, order, exit or close", token);
        const std::uint8_t function = entry ? 1 : 2;
        const Call call{w[1], w[1], function, ref, From::NextPoint, {}, text};
        const auto side = side_of(w[2]);
        const auto units = number<double>(w[3]);
        const auto leg = w[4] == "mkt" ? Leg{Price::Market} : price(w[4], text, market.tick);
        const Price at{leg.kind, leg.level};
        kinds.push_back(kind(at.kind));
        if (entry) return [=](Machine& m) { m.entry(call, side, units, cap, at); };
        return [=](Machine& m) { m.order(call, side, units, at); };
    }

    bool passed(double) override { return false; }

    void calculate(double, bool closing) override {
        const auto at = std::to_string(bar_) + "." + std::to_string(++calculation_);
        const auto position = setup_.units(machine_.held());
        if (!setup_.account && bar_ >= 4 && bar_ <= 7)
            calculations_.push_back(at + ":" + position + "/" + std::to_string(trades_.open.size())
                                    + "/" + std::to_string(trades_.closed));
        if (closing) positions_.push_back(position);
        const auto list = calls_.find(at);
        if (list != calls_.end())
            for (const auto& send : list->second) send(machine_);
    }

    void filled(const Fill& fill) override {
        if (fill.refused) return;
        if (setup_.account) {
            const auto trades = setup_.account->closed();
            closed_.insert(closed_.end(), trades.begin(), trades.end());
        } else trades_.record(fill);
        const auto* call = fill.margin ? nullptr : &sent_.at(fill.call.ref);
        const auto sign = fill.side == Side::Buy ? "+" : "-";
        const auto ticks = fixed(std::round(fill.price / setup_.market.tick), "tick");
        fills_.push_back(std::to_string(bar_) + ":" + (call ? call->name : "Margin") + ":" + sign
                         + setup_.units(fill.steps) + "@" + ticks + ":"
                         + (call ? call->kinds.at(fill.leg) : "mkt"));
    }

    void restore(const Program& p, double close) {
        State state;
        Account::State money;
        state.here = close;
        const auto see = [&](const std::string& id) {
            if (std::find(state.seen.begin(), state.seen.end(), id) == state.seen.end())
                state.seen.push_back(id);
        };
        if (p.before != "-")
            for (const auto& id : split(p.before, ',')) see(lot_id(id));

        if (p.lots != "-") {
            for (const auto& lot : split(p.lots, ',')) {
                const auto parts = split(lot, ':');
                const auto trade = split(parts.back(), '@');
                if (parts.size() != 2 || trade.size() != 2 || trade[0].find_first_of("+-") != 0)
                    invalid("id:signed units@tick", lot);
                const auto id = lot_id(parts[0]);
                const auto units = number<double>(trade[0].substr(1));
                const auto step = setup_.market.step;
                if (!pineforge::order_action::on_quantity_grid(units, step))
                    invalid("whole steps in lot", lot);
                const auto size = static_cast<Steps>(pineforge::order_action::held_step_count(units, step));
                const auto steps = trade[0].front() == '-' ? -size : size;
                const auto opened = number<Steps>(trade[1]) * setup_.market.tick;
                const auto ticket = ++state.tail;
                see(id);
                state.lots.push_back({ticket, id, 0, steps, size, opened, {}, {}});
                money.lots.push_back({ticket, steps, opened, 0});
            }
        }
        machine_.restore(std::move(state));
        setup_.account->restore(std::move(money));
    }

public:
    explicit Player(Setup& setup)
        : setup_(setup), machine_(setup.market, lot_rank, setup.account ? &*setup.account : nullptr) {}

    Result play(const Program& p, const Words& bars) {
        if (p.on_close != "yes" && p.on_close != "no") invalid("yes or no", p.on_close);
        const auto cap = number<std::size_t>(p.cap);
        if (!setup_.account && p.before != "-")
            for (const auto& id : split(p.before, ',')) remember(machine_, lot_id(id), setup_.market.step);

        // Read even calls whose calculation might not happen on this run.
        if (p.calls != "-") {
            for (auto list : split(p.calls, '|')) {
                if (!list.empty() && list.front() == ' ') list.erase(0, 1);
                if (!list.empty() && list.back() == ' ') list.pop_back();
                const auto tokens = words(list);
                if (tokens.size() < 2) invalid("calculation and calls", list);
                const auto& at = tokens.front();
                if (at.size() != 3 || at[0] < '0' || at[0] > (p.with_money() ? '9' : '8')
                    || at[1] != '.' || at[2] < '1' || at[2] > (p.with_money() ? '1' : '4'))
                    invalid("bar.calculation", at);
                auto& actions = calls_[at];
                for (std::size_t i = 1; i < tokens.size(); ++i)
                    actions.push_back(read_call(tokens[i], cap));
            }
        }

        Run run(machine_, When{!setup_.account, false, p.on_close == "yes"}, *this);
        const double tick = setup_.market.tick;
        for (; bar_ < p.closes(); ++bar_) {
            const auto b = split(bars[bar_], ',');
            if (b.size() != 4) invalid("open,high,low,close", bars[bar_]);
            const double open = number<Steps>(b[0]), high = number<Steps>(b[1]);
            const double low = number<Steps>(b[2]), close = number<Steps>(b[3]);
            calculation_ = 0;
            if (setup_.account && bar_ == 0) {
                restore(p, close * tick);
            } else {
                const bool low_first = p.first.empty() ? open - low <= high - open
                                                       : p.first.at(bar_ - 1) == 'L' || p.first.at(bar_ - 1) == 'l';
                run.open(open * tick);
                run.move((low_first ? low : high) * tick);
                run.move((low_first ? high : low) * tick);
            }
            run.close(close * tick);
        }
        calculation_ = 0;
        if (bars.size() > bar_) run.open(number<Steps>(bars.back()) * tick);
        return {join(fills_), join(calculations_), join(positions_, ","), std::move(closed_)};
    }
};

double signed_number(const std::string& value) {
    return !value.empty() && value.front() == '-' ? -number<double>(value.substr(1))
                                                   : number<double>(value);
}

Result expected(const Program& p, bool has_open) {
    Words fills;
    for (const auto& fill : words(p.fills)) {
        const auto fields = split(fill, ':');
        if (fields.size() != 4 || fields[1].empty()
            || (fields[3] != "mkt" && fields[3] != "lim" && fields[3] != "stp"))
            invalid("bar:call:units@tick:kind", fill);
        const auto bar = number<int>(fields[0]);
        const auto trade = split(fields[2], '@');
        if (bar > static_cast<int>(p.closes()) || trade.size() != 2 || trade[0].find_first_of("+-") != 0)
            invalid("signed units at a tick", fill);
        number<double>(trade[0].substr(1));
        if (bar == static_cast<int>(p.closes()) && !has_open) {
            if (p.with_money()) number<Steps>(trade[1]);
            continue;
        }
        number<Steps>(trade[1]);
        fills.push_back(fill);
    }
    for (const auto& calculation : words(p.calculations)) {
        const auto parts = split(calculation, ':');
        const auto at = split(parts.front(), '.');
        const auto counts = split(parts.back(), '/');
        if (parts.size() != 2 || at.size() != 2 || counts.size() != 3)
            invalid("bar.calculation:position/open/closed", calculation);
        number<int>(at[0]);
        number<int>(at[1]);
        signed_number(counts[0]);
        number<std::size_t>(counts[1]);
        number<std::size_t>(counts[2]);
    }
    const auto positions = split(p.positions, ',');
    if (positions.size() != p.closes())
        invalid(p.with_money() ? "ten positions" : "nine positions", p.positions);
    for (const auto& value : positions) signed_number(value);
    return {join(fills), p.calculations, p.positions};
}

std::string trade_difference(const std::string& column, const Setup& setup,
                             const std::vector<Account::Closed>& closed) {
    const auto want = words(column);
    const auto ticks = [&](double price) { return std::round(price / setup.market.tick); };
    const auto equal = [](double expected, double actual) {
        return std::abs(expected - actual) <= std::max(0.6e-6, 1.2e-7 * std::abs(expected));
    };
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto parts = split(want[i], ':');
        const auto trade = split(parts.front(), '@');
        const auto prices = split(trade.back(), '>');
        const auto figures = split(parts.back(), '/');
        if (parts.size() != 2 || trade.size() != 2 || prices.size() != 2 || figures.size() != 2)
            invalid("units@entry>exit:run-up/drawdown", want[i]);
        const auto units = number<double>(trade[0]);
        const auto entry = number<Steps>(prices[0]), exit = number<Steps>(prices[1]);
        const bool known = parts[1] != "?/?";
        const double best = known ? number<double>(figures[0]) : 0;
        const double worst = known ? signed_number(figures[1]) : 0;
        if (i >= closed.size()) continue;
        const auto& got = closed[i];
        const auto size = setup.units(std::abs(got.steps));
        if (units == number<double>(size) && entry == ticks(got.entry) && exit == ticks(got.exit)
            && (!known || (equal(best, got.run_up) && equal(worst, got.drawdown)))) continue;
        return "\n  trade " + std::to_string(i + 1) + ": expected " + want[i] + ", got "
            + size + "@" + fixed(ticks(got.entry), "entry") + ">" + fixed(ticks(got.exit), "exit")
            + ":" + fixed(got.run_up, "run-up") + "/" + fixed(got.drawdown, "drawdown");
    }
    if (want.size() == closed.size()) return {};
    return "\n  expected " + std::to_string(want.size()) + " trades, got "
        + std::to_string(closed.size());
}

std::string first_difference(const Result& want, const Result& got) {
    const bool fills = want.fills != got.fills;
    const auto a = fills ? words(want.fills) : split(want.positions, ',');
    const auto b = fills ? words(got.fills) : split(got.positions, ',');
    const auto pair = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
    const auto index = pair.first - a.begin();
    const auto where = fills ? "fill " + std::to_string(index + 1) : "close " + std::to_string(index);
    return "\n  first difference at " + where + ": expected "
        + (pair.first == a.end() ? "<end>" : *pair.first) + ", got "
        + (pair.second == b.end() ? "<end>" : *pair.second);
}

struct Counts {
    std::size_t programs = 0, equal = 0, fills = 0, calculations = 0, positions = 0;
    std::size_t trades = 0;
    Words details;
    bool errors = false;

    void unreadable(const std::string& label, const std::exception& error) {
        errors = true;
        std::cout << "NOT COMPARED " << label << ": " << error.what() << '\n';
    }

    void compare(const Program& p, const std::string& label, const std::string& column = {}) {
        const auto bars = words(p.bars);
        if (bars.size() != p.closes() && bars.size() != p.closes() + 1)
            invalid(p.with_money() ? "ten bars and optional open" : "nine bars and optional open", p.bars);
        const auto want = expected(p, bars.size() > p.closes());
        auto setup = read_account(p.account);
        const auto got = Player(setup).play(p, bars);
        const auto mismatch = column.empty() ? std::string{} : trade_difference(column, setup, got.closed);
        ++programs;
        Words differences;
        std::string first;
        const auto check = [&](const char* name, const std::string& a, const std::string& b,
                               std::size_t& count) {
            if (a == b) return;
            ++count;
            if (differences.empty()) first = "\n  expected " + a + "\n  got " + b;
            differences.push_back(name);
        };
        check("fills", want.fills, got.fills, fills);
        if (!p.with_money()) check("calculations", want.calculations, got.calculations, calculations);
        check("positions", want.positions, got.positions, positions);
        if (!mismatch.empty()) {
            ++trades;
            differences.push_back("trades");
        }
        if (differences.empty()) ++equal;
        else if (column.empty() ? p.with_money() || details.size() < 25 : details.size() < 5) {
            if (p.with_money()) {
                first += "\n  account " + p.account;
                if (want.fills != got.fills || want.positions != got.positions)
                    first += first_difference(want, got);
            }
            details.push_back("FAIL " + label + ": " + join(differences, ", ") + first + mismatch);
        }
    }

    bool print(const std::string& path, bool with_money = false, bool with_trades = false) const {
        std::cout << path << ": programs " << programs << ", equal " << equal
                  << ", fills differ " << fills;
        if (!with_money) std::cout << ", calculations differ " << calculations;
        std::cout << ", positions differ " << positions;
        if (with_trades) std::cout << ", trades differ " << trades;
        std::cout << '\n';
        for (const auto& detail : details) std::cout << detail << '\n';
        return !errors && programs == equal;
    }
};

bool table(const std::string& path) {
    const std::string header = "set\ttest\tn\tcap\torders on close\tids before\tbars\tcalls\tfills"
                               "\tcalculations\tposition at each close";
    const std::string money_header = "set\ttest\tn\taccount\tcap\torders on close\tids before"
                                     "\tlots before\tbars\tcalls\tfills\tposition at each close"
                                     "\tmargin calls\ttouches\tdecides\tfirst extreme"
                                     "\traw bars\tequity at each close";
    std::ifstream input(path);
    std::string line;
    const auto read_line = [&] {
        if (!std::getline(input, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    const bool with_trades = read_line() && line == money_header + "\ttrades";
    if (!with_trades && line != header && line != money_header) {
        std::cout << "NOT COMPARED " << path << ":1: expected header '" << header
                  << "', got '" << line << "'\n";
        return false;
    }
    const bool with_money = with_trades || line == money_header;
    const auto fields = with_trades ? 19U : with_money ? 18U : 11U;
    Counts counts;
    std::size_t lines = 1;
    while (read_line()) {
        ++lines;
        try {
            const auto row = split(line, '\t');
            if (row.size() != fields || std::find(row.begin(), row.end(), "") != row.end())
                invalid(std::to_string(fields) + " nonempty fields", line);
            if (row[1] != "fit" && row[1] != "blind") invalid("fit or blind", row[1]);
            number<std::size_t>(row[2]);
            const auto program = with_money
                ? Program{row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10], row[11], row[15]}
                : Program{row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10]};
            counts.compare(program, row[0] + " n=" + row[2], with_trades ? row.back() : "");
        } catch (const std::exception& error) {
            counts.unreadable(path + ":" + std::to_string(lines), error);
        }
    }
    if (input.bad() || !input.eof() || lines == 1) {
        std::cout << "NOT COMPARED " << path << ": expected complete nonempty table, got "
                  << lines - 1 << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    return counts.print(path, with_money, with_trades);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        Counts counts;
        std::size_t n = 0;
        for (const auto& program : programs) {
            const auto label = "program " + std::to_string(++n);
            try {
                counts.compare(program, label);
            } catch (const std::exception& error) {
                counts.unreadable(label, error);
            }
        }
        return counts.print("calculations") ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        if (!table(argv[i])) good = false;
    return good ? 0 : 1;
}
