#include "order_words.hpp"
#include "trade_print.hpp"

#include "../src/source/order_link_exit.hpp"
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
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace order_words;
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;

struct Program {
    std::string cap, on_close, before, bars, calls, fills, calculations, positions;
    std::string account, lots;
    std::string first; // the first extreme of bars 1 to 9, where the ticks cannot tell
    MoneySettings money;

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
    if (end.ec != std::errc{})
        throw std::range_error("expected " + std::string(field) + ", got '" + std::to_string(value) + "'");
    return std::string(digits, end.ptr);
}

struct Setup {
    Market market{0.001, 1};
    std::optional<Account> account;
    UnitScale scale{market.step};
};

Setup read_account(const std::string& text, const MoneySettings& settings) {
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
    terms.capital = signed_value(value(0, "capital="));
    terms.oldest_first = !settings.any;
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
    if (!market.step || !market.tick) recording_fault("the recorded step or tick is zero", text);
    market.slippage = slippage * market.tick;
    market.through = settings.through * market.tick;
    terms.point_value = number<double>(value(7, "point="));
    setup.account.emplace(market, terms);
    setup.scale = UnitScale(market.step);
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
    MoneyReadings money = {};
};

class Player : public Host {
    using Action = std::function<void(const pine::orders::Moment&)>;
    struct Sent {
        std::string name;
        Price::Kind price;
    };

    Setup& setup_;
    Machine machine_;
    pine::orders::Settings settings_;
    std::map<Moment, std::vector<Action>> calls_;
    std::vector<Sent> sent_;
    std::size_t bar_ = 0, calculation_ = 0;
    Trades trades_;
    std::vector<Account::Closed> closed_;
    Words fills_, calculations_, positions_;
    MoneyReadings money_;
    std::size_t closing_fills_ = 0;

    Action read_call(const std::string& name, std::string word) {
        const auto& market = setup_.market;
        const bool immediate = take_immediate(word);
        auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end())
            recording_fault("the recorded call has an empty field", word);
        if (word == "cancel_all") return [this](const auto&) { machine_.cancel_all(); };
        if (w.size() == 2 && (w[0] == "cancel" || w[0] == "cancel_close")) {
            const auto id = w[0] == "cancel" ? lot_id(w[1]) : close_key(w[1]);
            return [this, id](const auto&) { machine_.cancel(id); };
        }

        const auto ref = sent_.size();
        const auto text = ref + 1;
        sent_.push_back({name, Price::Market});
        const bool all = word == "close_all";
        if (all || (w[0] == "close" && w.size() == 4)) {
            pine::orders::CloseCall call{};
            call.immediately = immediate;
            call.text = text;
            call.ref = ref;
            if (all) return [this, call](const auto& now) {
                pine::orders::close_all(machine_, settings_, now, call);
            };
            call.entry_id = lot_id(w[1]);
            call.number = close_index(w[3]);
            read_size(call, w[2]);
            return [this, call](const auto& now) {
                pine::orders::close(machine_, settings_, now, call);
            };
        }
        const bool exit = w[0] == "exit";
        Group group;
        if (w.size() == (exit ? 7U : 6U)) {
            group = group_of(w.back(), exit);
            w.pop_back();
        }
        if (exit && w.size() == 6) {
            pine::orders::ExitCall call{};
            call.id = w[1];
            if (w[2] != "*") call.from_entry = lot_id(w[2]);
            read_size(call, w[3]);
            side_of(w[4]); // The held lot determines the side of its exit.
            const Levels levels(w[5], market.tick, true);
            call.limit = levels.limit;
            call.stop = levels.stop;
            call.trail_price = levels.trail_price;
            call.profit = levels.profit;
            call.loss = levels.loss;
            call.trail_points = levels.trail_points;
            call.trail_offset = levels.offset;
            call.group = group.name;
            call.limit_text = call.stop_text = call.trail_text = text;
            call.ref = ref;
            return [this, call](const auto&) { pineforge::source::submit_exit(machine_, settings_, call); };
        }
        const bool entry = w[0] == "entry";
        if ((!entry && w[0] != "order") || w.size() != 5) invalid("entry, order, exit or close", word);
        const auto function = entry ? pine::orders::Function::Entry : pine::orders::Function::Order;
        const Call call{w[1], w[1], function, ref, From::NextPoint, group, text};
        const auto side = side_of(w[2]);
        const auto units = number<double>(w[3]);
        Price at;
        if (w[4] != "mkt") {
            const Levels levels(w[4], market.tick, false);
            at = pine::orders::terms(levels.limit, levels.stop);
        }
        sent_.back().price = at.kind;
        return [this, entry, call, side, units, at](const auto&) {
            if (entry) machine_.entry(call, side, units, settings_.entries, at);
            else machine_.order(call, side, units, at);
        };
    }

    bool passed(double) override { return false; }

    void calculate(double price, bool closing) override {
        const Moment at{bar_, ++calculation_};
        const auto position = setup_.scale.units(machine_.held());
        const double balance = setup_.account ? setup_.account->equity(price) : 0;
        if (setup_.account)
            money_.record(at, position, balance, closing);
        else if (bar_ >= 4 && bar_ <= 7)
            calculations_.push_back(stamp(at) + ":" + position + "/" + std::to_string(trades_.open.size())
                                    + "/" + std::to_string(trades_.closed));
        if (closing) {
            positions_.push_back(position);
            closing_fills_ = fills_.size();
        }
        const auto list = calls_.find(at);
        if (list != calls_.end())
            for (const auto& send : list->second) send({price, balance, 1, closing});
    }

    void filled(const Fill& fill) override {
        if (fill.refused) return;
        if (setup_.account) {
            const auto trades = setup_.account->closed();
            closed_.insert(closed_.end(), trades.begin(), trades.end());
        } else trades_.record(fill);
        const auto* call = fill.margin ? nullptr : &sent_.at(machine_.sender(fill).ref);
        const auto sign = fill.side == Side::Buy ? "+" : "-";
        const auto ticks = fixed(std::round(fill.price / setup_.market.tick), "tick");
        // An armed stop-limit has a working limit, but retains its call kind.
        const auto price = call && call->price == Price::StopLimit ? call->price : fill.price_order.kind;
        fills_.push_back(std::to_string(bar_) + ":" + (call ? call->name : "Margin") + ":" + sign
                         + setup_.scale.units(fill.steps) + "@" + ticks + ":" + kind(price));
    }

    void restore(const Program& p, double close) {
        Machine::Snapshot saved;
        auto& state = saved.broker;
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
                state.lots.push_back({ticket, id, steps, size, opened, {}});
                money.lots.push_back({ticket, steps, opened, 0});
            }
        }
        machine_.restore(std::move(saved));
        setup_.account->restore(std::move(money));
    }

public:
    explicit Player(Setup& setup)
        : setup_(setup), machine_(setup.market, lot_rank, setup.account ? &*setup.account : nullptr),
          settings_{setup.market.step, setup.market.tick, 1} {}

    Result play(const Program& p, const Words& bars, trade_print::Row& print) {
        if (p.on_close != "yes" && p.on_close != "no") invalid("yes or no", p.on_close);
        settings_.entries = number<std::size_t>(p.cap);
        settings_.close_by_id = p.money.any;
        if (!setup_.account && p.before != "-")
            for (const auto& id : split(p.before, ',')) remember(machine_, lot_id(id), setup_.market.step);

        // Read even calls whose calculation might not happen on this run.
        read_calls(p.calls, p.closes(), p.money.expected.calculations,
            [&](Moment at, const std::string& name, const std::string& word) {
                calls_[at].push_back(read_call(name, word));
            });

        Run run(machine_, When{!setup_.account || p.money.after_fills, false, p.on_close == "yes"}, *this);
        const double tick = setup_.market.tick;
        for (; bar_ < p.closes(); ++bar_) {
            const auto b = split(bars[bar_], ',');
            if (b.size() != 4) invalid("open,high,low,close", bars[bar_]);
            const double open = number<Steps>(b[0]), high = number<Steps>(b[1]);
            const double low = number<Steps>(b[2]), close = number<Steps>(b[3]);
            calculation_ = 0;
            if (setup_.account && bar_ == 0) {
                calculation_ = p.money.first - 1;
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
        // The next open settles trades but is outside the calculations.
        if (bars.size() > bar_ && bars.back() != "?") {
            Run settlement(machine_, {}, *this);
            settlement.open(number<Steps>(bars.back()) * tick);
        }
        // The extended fill record ends before the clean-up orders of
        // the last close. The trades column can include their settlements.
        if (p.money.has_readings()) fills_.resize(closing_fills_);
        print.capture([&](auto& out) {
            out.played.holding(machine_, setup_.scale.units(machine_.held()));
        });
        return {join(fills_), join(calculations_), join(positions_, ","), std::move(closed_),
                std::move(money_)};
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
            || (fields[3] != "mkt" && fields[3] != "lim" && fields[3] != "stp" && fields[3] != "sl"))
            invalid("bar:call:units@tick:kind", fill);
        const auto bar = number<int>(fields[0]);
        const auto trade = split(fields[2], '@');
        if (trade.size() != 2 || trade[0].find_first_of("+-") != 0)
            invalid("signed units at a tick", fill);
        if (bar > static_cast<int>(p.closes()) ||
            (bar == static_cast<int>(p.closes()) && (p.money.has_readings() || !has_open)))
            recording_fault("recorded fill outside the window", fill);
        number<double>(trade[0].substr(1));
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
        recording_fault("position count differs from the number of closes", p.positions);
    for (const auto& value : positions) signed_number(value);
    return {join(fills), p.calculations, p.positions, {}, p.money.expected};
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
        const auto size = setup.scale.units(std::abs(got.steps));
        if (same_units(units, size) && entry == ticks(got.entry) && exit == ticks(got.exit)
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

struct Counts : TableCounts {
    std::size_t fills = 0, calculations = 0, positions = 0;
    std::size_t equity = 0, trades = 0;
    Words details;

    void compare(const Program& p, const std::string& path, const std::string& label,
                 trade_print::Row& print, const std::string& column = {}) {
        const auto bars = words(p.bars);
        if (bars.size() != p.closes() && bars.size() != p.closes() + 1)
            recording_fault("the chart does not span the recorded window", p.bars);
        if (!p.first.empty() && p.first.size() < p.closes() - 1)
            recording_fault("the recording lacks a first extreme after the first bar", p.first);
        const auto want = expected(p, bars.size() > p.closes() && bars.back() != "?");
        auto setup = read_account(p.account, p.money);
        print.capture([&](auto& out) {
            out.tick = setup.market.tick;
            out.recorded.fills = want.fills;
            out.recorded.closes = want.positions;
            if (column.empty()) return;
            out.recorded.trades.emplace();
            for (const auto& word : words(column)) {
                const auto at = word.find('@'), end = word.find('>'), colon = word.find(':');
                const auto entry = trade_print::decimal(word.substr(at + 1, end - at - 1));
                const auto exit = trade_print::decimal(word.substr(end + 1, colon - end - 1));
                const auto size = trade_print::decimal(word.substr(0, at));
                if (!entry || !exit || !size) return out.recorded.trades.reset();
                out.recorded.trades->push_back({{}, {}, *entry * setup.market.tick, *exit * setup.market.tick, size});
            }
        });
        const auto got = Player(setup).play(p, bars, print);
        print.status = "played";
        print.capture([&](auto& out) {
            out.played.fills = got.fills;
            out.played.closes = got.positions;
            if (!setup.account) return;
            out.played.trades.emplace();
            for (const auto& t : got.closed)
                out.played.trades->push_back({{}, {}, t.entry, t.exit,
                    trade_print::decimal(setup.scale.units(std::abs(t.steps))), t.steps > 0 ? "long" : "short"});
        });
        const auto mismatch = column.empty() ? std::string{} : trade_difference(column, setup, got.closed);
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
        if (!want.money.calculations.empty())
            check("calculations", join(want.money.calculations), join(got.money.calculations), calculations);
        if (!want.money.equity.empty())
            check("equity", join(want.money.equity), join(got.money.equity), equity);
        check("positions", want.positions, got.positions, positions);
        if (!mismatch.empty()) {
            ++trades;
            differences.push_back("trades");
        }
        compared(path, label);
        if (differences.empty()) {
            ++equal;
            print.grade = "equal";
            return;
        }
        ++different;
        print.grade = "different";
        print.capture([&](auto& out) { out.reason = join(differences, ", "); });
        if (column.empty() ? p.with_money() || details.size() < 25 : details.size() < 5) {
            if (p.with_money()) {
                first += "\n  account " + p.account;
                if (want.fills != got.fills || want.positions != got.positions)
                    first += first_difference(want, got);
            }
            details.push_back("FAIL " + label + ": " + join(differences, ", ") + first + mismatch);
        }
    }

    bool print(const std::string& path, bool with_money = false, bool with_trades = false) const {
        std::cout << path << ": fills differ " << fills;
        if (!with_money || calculations) std::cout << ", calculations differ " << calculations;
        if (equity) std::cout << ", equity differ " << equity;
        std::cout << ", positions differ " << positions;
        if (with_trades) std::cout << ", trades differ " << trades;
        std::cout << '\n';
        for (const auto& detail : details) std::cout << detail << '\n';
        return summary(path) && read == equal;
    }
};

bool table(std::istream& input, const std::string& path, const char* output) {
    const std::string header = "set\ttest\tn\tcap\torders on close\tids before\tbars\tcalls\tfills"
                               "\tcalculations\tposition at each close";
    std::string line;
    const auto read_line = [&] {
        if (!std::getline(input, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    read_line();
    const auto fields = split(line, '\t');
    const bool with_trades = fields.back() == "trades";
    const auto prefix = with_trades ? line.substr(0, line.rfind('\t')) : line;
    const bool extended = prefix == std::string(money_header) + money_columns;
    const bool with_money = extended || prefix == money_header;
    if (!with_money && line != header) {
        std::cout << (line.empty() ? "NOT COMPARED " : "FAIL ") << path
                  << ":1: expected plain or money header '" << header
                  << "', got '" << line << "'\n";
        return false;
    }
    Counts counts;
    if (!counts.load_ceiling(path)) return false;
    while (read_line()) {
        ++counts.read;
        const auto row = split(line, '\t');
        const auto label = recording_name(row, counts.read + 1);
        const auto where = path + ":" + std::to_string(counts.read + 1);
        trade_print::Row print("test_order_calculations", path, "machine", counts.read + 1, &row, output);
        try {
            check_fields(row, fields);
            if (row[1] != "fit" && row[1] != "blind" && row[1] != "recorded")
                invalid("fit, blind or recorded", row[1]);
            number<std::size_t>(row[2]);
            auto program = with_money
                ? Program{row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10], row[11], row[15]}
                : Program{row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10]};
            if (extended) program.money.read(row, program.closes());
            counts.compare(program, path, label, print, with_trades ? row.back() : "");
        } catch (const InvalidRecording& error) {
            print.error(error.what());
            counts.not_compared(where, label, error.what());
        } catch (const std::exception& error) {
            print.grade = "different";
            print.error(error.what());
            counts.failed(where, label, error);
        }
    }
    if (input.bad() || !input.eof() || !counts.read) {
        std::cout << "NOT COMPARED " << path << ": expected complete nonempty table, got "
                  << counts.read << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    return counts.print(path, with_money, with_trades);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        Counts counts;
        const std::string path = "calculations";
        if (!counts.load_ceiling(path)) return 1;
        for (const auto& program : programs) {
            const auto label = "program " + std::to_string(++counts.read);
            trade_print::Row print("test_order_calculations", path, "machine", counts.read);
            try {
                counts.compare(program, path, label, print);
            } catch (const InvalidRecording& error) {
                print.error(error.what());
                counts.not_compared(path, label, error.what());
            } catch (const std::exception& error) {
                print.grade = "different";
                print.error(error.what());
                counts.failed(path, label, error);
            }
        }
        std::istringstream sample(money_example);
        const bool money = table(sample, "money calculations", trade_print::output());
        std::istringstream trades(money_trade_example);
        const bool settlements = table(trades, "money settlements", trade_print::output());
        const bool outcomes = check_money_outcomes([](std::istream& input, const std::string& name) {
            return table(input, name, nullptr);
        });
        return counts.print(path) && money && settlements && outcomes ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i) {
        std::ifstream input(argv[i]);
        if (!table(input, argv[i], trade_print::output())) good = false;
    }
    return good ? 0 : 1;
}
