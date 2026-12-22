// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "order_words.hpp"
#include "trade_print.hpp"
#include "../src/source/order_link_run.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {
// Borrow the run the strategy host started, including its pending orders.
struct OrderLinkTest {
    static auto& active(const OrderLink& link) {
        if (!link.run_) throw std::logic_error("expected an active order link, got none");
        return *link.run_;
    }

    // Rule 4: only the opposite balance immediately before the call
    // belongs to the closing part. A later call can change the book.
    template<class Submit>
    static double entry_units(const OrderLink& link, const std::string& id, Submit submit) {
        const auto& run = active(link);
        const auto before = run.machine.projected();
        submit();
        for (const auto& order : run.machine.orders()) {
            if (order.terms.key != id || order.price.kind != order_machine::Price::Market) continue;
            const auto along = order.side == order_machine::Side::Buy ? before : -before;
            return order_action::step_units(order.steps + std::min<order_machine::Steps>(0, along),
                                            run.market.step);
        }
        return std::numeric_limits<double>::quiet_NaN();
    }
};
} // namespace pineforge::source

namespace order_link_replay {
using order_words::Words;
using order_words::close_key;
using order_words::invalid;
using order_words::number;
using order_words::recording_fault;
using order_words::split;
using order_words::words;
using pineforge::Bar;
namespace source = pineforge::source;

struct Table { const char* name; const char* text; };

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t interval = 15 * 60'000;
constexpr double step = 0.01;
constexpr double tick = 0.001;

struct NotPlayed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline std::string value(double n) {
    std::ostringstream text;
    text << std::setprecision(12) << n;
    return text.str();
}

inline double signed_number(const std::string& text) {
    return order_words::signed_value(text);
}

inline Bar point(double price, std::int64_t time) {
    return {price, price, price, price, 1, time};
}

inline std::vector<Bar> chart(const std::string& text) {
    const auto fields = words(text);
    if (fields.size() < 2) invalid("UTC time and bars", text);
    std::tm utc{};
    std::istringstream stamp(fields.front());
    stamp >> std::get_time(&utc, "%Y-%m-%dT%H:%MZ");
    if (stamp.fail() || stamp.peek() != EOF) invalid("UTC time", fields.front());
    auto time = static_cast<std::int64_t>(timegm(&utc)) * 1000;
    std::vector<Bar> bars;
    for (std::size_t i = 1; i < fields.size(); ++i) {
        const auto p = split(fields[i], ',');
        if (p.size() != 4) invalid("open,high,low,close", fields[i]);
        bars.push_back({number<double>(p[0]), number<double>(p[1]),
                        number<double>(p[2]), number<double>(p[3]), 1, time});
        time += interval;
    }
    return bars;
}

enum class Kind { Entry, Order, Close, CloseAll, Exit, Cancel, CancelAll };

struct Call {
    Kind kind;
    std::string name, id;
    std::string from{};
    bool buy = false;
    double qty = omitted, percent = omitted, limit = omitted, stop = omitted;
    std::uint64_t site = 0;
    double trail_points = omitted, offset = omitted, trail_price = omitted;
    double profit = omitted, loss = omitted;
    std::string group{};
    int group_kind = 0;
    bool immediate = false;

    void size(const std::string& wish) {
        order_words::read_size(*this, wish);
    }
};
using Calls = std::vector<Call>;

// Ordinary prices are distances past the calling close. A fixed price
// belongs to the first close of the series or to the stated level.
struct Prices {
    double first, level;
    bool later;
    double target = omitted;

    void set(Call& call, std::string word, double close) {
        if (word.size() < 4) invalid("price", word);
        const bool fixed = word.back() == '@';
        if (fixed) word.pop_back();
        const bool stop = word.compare(0, 3, "stp") == 0;
        if (!stop && word.compare(0, 3, "lim") != 0) invalid("limit or stop", word);
        auto& price = stop ? call.stop : call.limit;
        if (!std::isnan(price)) recording_fault("the recording repeats a price leg", word);
        const auto distance = word.substr(3);
        const double base = std::isfinite(level) ? level : fixed ? first : close;
        const double past = order_words::price_distance(distance, base, fixed, later);
        price = base + (call.buy == stop ? -past : past);
        if (later && fixed && distance.empty()) {
            if (std::isfinite(target) && price != target) invalid("one later level", word);
            target = price;
        }
    }
};

inline std::string lot_id(const std::string& id) {
    if (id.compare(0, 12, "Margin_call_") == 0) return "Margin call " + id.substr(12);
    if (id == "close_all") return close_key("all");
    if (id.compare(0, 10, "close_line") == 0 &&
        id.find_first_not_of("0123456789", 10) == std::string::npos)
        return close_key(id.substr(6));
    return id;
}

inline Call seed(const std::string& lot, const std::string& name) {
    const auto sign = lot.find_first_of("+-");
    if (!sign || sign == std::string::npos) invalid("signed lot", lot);
    Call call{Kind::Order, name, lot_id(lot.substr(0, sign))};
    call.buy = lot[sign] == '+';
    call.qty = number<double>(lot.substr(sign + 1));
    if (!call.qty) recording_fault("the recorded lot has zero units", lot);
    return call;
}

struct Reader {
    Prices prices;
    std::map<std::string, std::uint64_t> sites;

    std::uint64_t site(const std::string& line) {
        if (line.compare(0, 4, "line") == 0 && line.size() > 4 &&
            line.find_first_not_of("0123456789", 4) == std::string::npos) {
            const int n = number<int>(line.substr(4));
            if (n == 0) recording_fault("the recorded close line is zero", line);
            return n;
        }
        // Earlier tables also have symbolic sites, such as Q and lineQ.
        return sites.emplace(line, (std::uint64_t{1} << 32) + sites.size()).first->second;
    }

    template<class SetPrices>
    Call parse(std::string word, const std::string& name, SetPrices set_prices,
               bool named = false) {
        const bool immediate = order_words::take_immediate(word);
        const auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end())
            recording_fault("the recorded call has an empty field", word);
        if (word == "cancel_all") return {Kind::CancelAll, name, {}};
        if (word == "close_all") {
            Call call{Kind::CloseAll, name, close_key("all")};
            call.immediate = immediate;
            return call;
        }
        if (w[0] == "cancel" && w.size() == 2) return {Kind::Cancel, name, lot_id(w[1])};
        if (w[0] == "cancel_close" && w.size() == 2)
            return {Kind::Cancel, name, close_key(w[1])};
        if (w[0] == "close" && w.size() == 4) {
            Call call{Kind::Close, name, lot_id(w[1])};
            call.size(w[2]);
            call.immediate = immediate;
            // A site can name different entries on successive calls.
            call.site = site(w[3]);
            return call;
        }
        const bool exit = w[0] == "exit";
        const bool entry = w[0] == "entry";
        const auto fields = exit ? 6U : 5U;
        const bool grouped = named && w.size() == fields + 1;
        if (!entry && !exit && w[0] != "order") {
            if (w[0] != "close" && w[0] != "close_all" && w[0] != "cancel" &&
                w[0] != "cancel_all" && w[0] != "cancel_close")
                throw NotPlayed("no host call for " + w[0]);
            invalid("call", word);
        }
        const bool short_order = !named && w[0] == "order" && w.size() == 4;
        if (!grouped && !short_order && w.size() != fields) invalid("call", word);
        Call call{exit ? Kind::Exit : entry ? Kind::Entry : Kind::Order, name, w[1]};
        if (exit) {
            if (w[2] != "*") call.from = lot_id(w[2]);
            call.size(w[3]);
            call.buy = order_words::side_of(w[4]) == order_words::Side::Buy;
        } else {
            call.buy = order_words::side_of(w[2]) == order_words::Side::Buy;
            call.qty = number<double>(w[3]);
        }
        if (!short_order && (exit || w[fields - 1] != "mkt"))
            set_prices(call, w[fields - 1]);
        if (grouped) {
            const auto group = order_words::group_of(w.back(), exit);
            call.group_kind = group.kind == pineforge::order_machine::Group::Cancel ? 1 : 2;
            call.group = group.name;
        }
        return call;
    }

    Calls list(std::string text, const std::string& prefix, double close) {
        if (!text.empty() && text.front() == ' ') text.erase(0, 1);
        if (!text.empty() && text.back() == ' ') text.pop_back();
        Calls calls;
        const auto set_prices = [&](Call& call, const std::string& price) {
            if (call.kind != Kind::Exit) return prices.set(call, price, close);
            for (const auto& leg : split(price, '+')) prices.set(call, leg, close);
        };
        for (const auto& word : words(text))
            calls.push_back(parse(word, prefix + std::to_string(calls.size() + 1), set_prices));
        return calls;
    }
};

inline std::string label(const std::string& comment, const std::string& id) {
    return comment.empty() ? "unnamed(" + id + ")" : comment;
}

struct Program {
    source::PineStrategyConfig config;
    double price_tick = tick, quantity_step = step, point_value = 1;
    std::vector<Bar> bars;
    std::vector<Bar> lower;
    std::vector<Calls> script;
    order_words::ProgramCycle cycle;
    std::size_t history = 0, seed_count = 0, start = 0;
    pineforge::order_machine::Ticket next_call = 0;

    // One round trip per earlier id, in first-open order.
    void remember(const std::string& id) {
        Call order{Kind::Order, "history", id};
        order.qty = step;
        order.buy = true;
        script.push_back({order});
        order.buy = false;
        script.push_back({order});
        ++history;
    }

    void prepend_setup(std::int64_t spacing = interval) {
        const auto first = bars.front();
        bars.insert(bars.begin(), start, point(first.open, first.timestamp));
        for (std::size_t i = 0; i < start; ++i)
            bars[i].timestamp -= static_cast<std::int64_t>(start - i) * spacing;
    }

    void price_seeds(const order_words::SeedPrices& table, std::size_t line) {
        const auto prices = table.for_lots(line, seed_count);
        if (prices.empty()) return;
        // Move setup back one interval. The extra close sends no orders.
        bars.insert(bars.begin(), point(bars.front().open, bars.front().timestamp - interval));
        script.insert(script.begin() + start, Calls{});
        ++start;
        order_words::price_seed_bars(bars, 2 * history, prices);
    }

    Program() = default;

    Program(const Words& row, bool has_bars, const order_words::Window* window = nullptr) {
        const auto& when = row[4];
        const bool five = when == "open, five bars" || when == "close, five bars";
        const bool level = when == "level" || when.compare(0, 6, "level ") == 0;
        const bool repeat = when == "a later bar, every bar";
        const bool later = repeat || when == "a later bar";
        if (!five && !level && !later && when != "open" && when != "close")
            throw NotPlayed("unknown fill time: " + when);
        if (row.back() != "FIFO" && row.back() != "ANY")
            throw NotPlayed("unknown close rule: " + row.back());
        config.initial_capital = 1e12;
        config.pyramiding = number<int>(row[3]);
        config.process_orders_on_close = when == "close" || when == "close, five bars";
        config.close_entries_rule_any = row.back() == "ANY";

        // Remember earlier ids by trading one step round trip for each.
        if (has_bars && row[13] != "-") {
            for (const auto& id : split(row[13], ',')) {
                if (id.empty()) recording_fault("the recording has an empty earlier id", row[13]);
                remember(lot_id(id));
            }
        }
        const auto lots = words(row[5]);
        seed_count = lots.size();
        start = script.size() + seed_count;

        // Without a companion window, a single calculation has a
        // preceding bar for resting calls.
        std::size_t prior = five || level ? 0 : 1;
        const auto rounds = split(row[7], '|');
        if (rounds.size() != (five ? 5U : 1U)) invalid("one list per calculation", row[7]);
        if (window) {
            cycle = order_words::ProgramCycle(*window, seed_count, row[6], rounds.size(), later);
            bars = *window;
            start = cycle.start;
            prior = cycle.calls;
        } else if (has_bars) {
            bars = chart(row[14]);
            if ((!level && bars.size() != (five ? 6U : 3U)) ||
                (level && when != "level" && bars.size() < 2))
                invalid("bars for " + when, row[14]);
        } else {
            // The short table records price relations only. Vary the close
            // slightly so a non-fixed price belongs to one calculation.
            const int count = later || five ? 6 : 3;
            for (int i = 0; i < count; ++i) {
                const double price = 1000 + (later ? 0 : (i - static_cast<int>(prior)) * 0.125);
                bars.push_back(point(price, 1'735'689'600'000LL + i * interval));
            }
        }
        script.resize(start);
        for (std::size_t i = 0; i < seed_count; ++i)
            script[2 * history + cycle.seed_bar(i)].push_back(seed(lots[i], "S" + std::to_string(i + 1)));
        const double target = level && when != "level" ? number<double>(when.substr(6)) : omitted;
        Reader reader{{bars[prior].close, target, later}, {}};
        if (prior && !cycle.together()) script.push_back(reader.list(row[6], "R", bars[prior - 1].close));
        else if (row[6] != "-") invalid("no preceding calls for " + when, row[6]);
        for (std::size_t i = 0; i < rounds.size(); ++i) {
            const auto prefix = five ? std::string(1, "abcde"[i]) : "";
            script.push_back(reader.list(rounds[i], prefix, bars[i + prior].close));
        }
        if (later) {
            if (!std::isfinite(reader.prices.target)) invalid("later price", row[7]);
            if (!window) {
                bars.back() = point(reader.prices.target, bars.back().timestamp);
                if (repeat) script.resize(start + bars.size() - 1, script.back());
            } else if (repeat) {
                while (script.size() < cycle.cleanup)
                    script.push_back(reader.list(rounds.front(), "", bars[script.size()].close));
            }
        }
        if (window) {
            script.resize(bars.size());
            // Z reports what is left open. Cancel without trading it again.
            script[cycle.cleanup].push_back({Kind::CancelAll, {}, {}});
            return;
        }
        script.resize(start + bars.size());
        prepend_setup();
    }
};

class Player : public source::PineStrategyHost {
    const Program& program_;
    std::size_t next_ = 0, calculation_number_ = 0;
    std::string problem_;

protected:
    // Numbers spent by waiting margin calls that cancel_all took away before
    // their issue (d467314e4: each still uses one up, as recorded).
    std::size_t spent_numbers_ = 0;
    std::size_t calculation_number() const { return calculation_number_; }

    void send(const Call& c) {
        switch (c.kind) {
        case Kind::Entry:
            strategy_entry(c.id, c.buy, c.limit, c.stop, c.qty, comment(c),
                           c.group, c.group_kind);
            break;
        case Kind::Order:
            strategy_order(c.id, c.buy, c.qty, c.limit, c.stop,
                           c.group, c.group_kind, comment(c));
            break;
        case Kind::Close:
            strategy_close(c.id, c.name, c.qty, c.percent, c.immediate, c.site);
            break;
        case Kind::CloseAll:
            // The generated immediate form is an unsized close with no id.
            if (c.immediate) strategy_close({}, c.name, omitted, omitted, true);
            else strategy_close_all(c.name);
            break;
        case Kind::Exit:
            send_exit(c, std::isnan(c.percent) ? 100 : c.percent);
            break;
        case Kind::Cancel:
            strategy_cancel(c.id);
            break;
        case Kind::CancelAll:
        {
            // A waiting margin call with no number yet (no close scope, no lot
            // id) spends one when cancel_all takes it away.
            const auto& orders = source::OrderLinkTest::active(link_).machine.orders();
            if (std::any_of(orders.begin(), orders.end(), [](const auto& order) {
                    return order.margin && !order.close && order.terms.lot_id.empty();
                }))
                ++spent_numbers_;
            strategy_cancel_all();
            break;
        }
        }
    }

private:
    void check_start(double mark) {
        const auto& p = program_;
        const auto open = native_open_lots(mark);
        const auto expected = p.seed_count;
        if (closed_trade_count() != p.history || open.size() != expected) {
            problem_ = "expected earlier trades " + std::to_string(p.history) +
                ", open lots " + std::to_string(expected) + "; got " +
                std::to_string(closed_trade_count()) + ", " + std::to_string(open.size());
            return;
        }
        for (std::size_t i = 0; i < p.history; ++i) {
            const auto trade = closed_trade(i);
            const auto& entry = p.script[2 * i].front();
            const auto& exit = p.script[2 * i + 1].front();
            if (!trade.is_long || trade.entry_id != entry.id ||
                trade.exit_id != exit.id || trade.entry_comment != comment(entry) ||
                trade.exit_comment != comment(exit) || !(std::abs(trade.qty - entry.qty) < 1e-9)) {
                problem_ = "expected earlier round trip " + entry.id + " " +
                    value(entry.qty) + ", got " + trade.entry_id + ">" + trade.exit_id + " " +
                    value(trade.is_long ? trade.qty : -trade.qty);
                return;
            }
        }
        for (std::size_t i = 0; i < open.size(); ++i) {
            const auto& batch = p.script[2 * p.history + p.cycle.seed_bar(i)];
            const auto& lot = batch.at(p.cycle.together() ? i : 0);
            const auto qty = lot.buy ? lot.qty : -lot.qty;
            if (open[i].entry_label != lot.id || open[i].entry_comment != comment(lot) ||
                !(std::abs(open[i].signed_units - qty) < 1e-9)) {
                std::ostringstream error;
                error << "expected lot " << lot.name << ' ' << lot.id << ' ' << qty
                      << ", got " << open[i].entry_comment << ' ' << open[i].entry_label
                      << ' ' << open[i].signed_units;
                problem_ = error.str();
                return;
            }
        }
    }

protected:
    const Program& program() const { return program_; }
    virtual void calculation(std::size_t, const Bar&) {}
    virtual const Calls& commands(std::size_t index) const { return program_.script.at(index); }
    virtual std::string comment(const Call& c) const { return c.name; }
    virtual void send_exit(const Call& c, double percent) {
        strategy_exit(c.id, c.from, c.limit, c.stop, c.trail_points, c.offset, c.trail_price,
                      percent, c.name, c.qty, c.group, c.profit, c.loss);
    }

public:
    explicit Player(const Program& p) : program_(p) {
        attach_pine_execution_adapter();
        configure_pine_strategy(p.config);
    }

    void on_source_bar(const Bar& bar) override {
        if (!problem_.empty()) return;
        if (next_ >= program_.bars.size() || pine_bar_index() != static_cast<int>(next_)) {
            problem_ = "expected bar " + std::to_string(next_) + ", got " +
                       std::to_string(pine_bar_index());
            return;
        }
        ++calculation_number_;
        if (next_ == program_.start && calculation_number_ == 1) check_start(bar.close);
        if (!problem_.empty()) return;
        calculation(next_, bar);
        for (const auto& call : commands(next_)) send(call);
        if (source::OrderLinkTest::active(link_).closing) {
            ++next_;
            calculation_number_ = 0;
        }
    }

    void play() {
        pineforge::SymInfo symbol;
        symbol.type = "metal";
        symbol.mintick = program_.price_tick;
        symbol.qty_step = program_.quantity_step;
        symbol.pointvalue = program_.point_value;
        const int count = static_cast<int>(program_.bars.size());
        const auto& lower = program_.lower;
        if (lower.empty()) {
            run(program_.bars.data(), count, "15", "15", {}, symbol);
        } else {
            run(lower.data(), static_cast<int>(lower.size()), "5", "30", {}, symbol,
                nullptr, /*bar_magnifier=*/true, 4, pineforge::MagnifierDistribution::ENDPOINTS);
        }
        if (!problem_.empty()) throw NotPlayed(problem_);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count ||
            next_ != program_.bars.size()) {
            std::ostringstream error;
            error << "expected status 0, error '', " << count << " bars and closes; got "
                  << last_run_status() << ", '" << last_error() << "', "
                  << script_bars_processed() << " bars, " << next_ << " closes";
            throw NotPlayed(error.str());
        }
    }
};

struct Fill {
    int bar;
    std::string name;
    double units, ticks;
    std::string kind;

    bool operator==(const Fill& other) const {
        return bar == other.bar && name == other.name && kind == other.kind &&
               std::abs(units - other.units) < 1e-9 && std::abs(ticks - other.ticks) < 1e-7;
    }
};

inline std::string describe(const Fill& fill) {
    return std::to_string(fill.bar) + ":" + fill.name + ":" + (fill.units > 0 ? "+" : "") +
           value(fill.units) + "@" + value(fill.ticks) + ":" + fill.kind;
}

inline std::string print_fills(const std::vector<Fill>& fills) {
    Words result;
    for (const auto& f : fills)
        result.push_back(std::to_string(f.bar) + ":" + f.name + ":" + (f.units > 0 ? "+" : "") +
                         trade_print::number(f.units) + "@" + trade_print::number(f.ticks) + ":" + f.kind);
    return order_words::join(result);
}

inline std::vector<Fill> read_fills(const std::string& text, int bars) {
    std::vector<Fill> fills;
    for (const auto& token : words(text)) {
        const auto f = split(token, ':');
        if (f.size() != 4 || f[1].empty() ||
            (f[3] != "mkt" && f[3] != "lim" && f[3] != "stp" && f[3] != "sl"))
            invalid("bar:call:units@tick:kind", token);
        const auto bar = number<int>(f[0]);
        const auto trade = split(f[2], '@');
        if (bar >= bars) recording_fault("recorded fill outside the window", token);
        if (trade.size() != 2 || trade[0].find_first_of("+-") != 0)
            invalid("signed fill on a chart bar", token);
        const auto units = signed_number(trade[0]);
        if (!units) recording_fault("the recorded fill has zero units", token);
        fills.push_back({bar, f[1], units, number<double>(trade[1]), f[3]});
    }
    return fills;
}

// A fill can emit several actions. FIFO can then split one of those
// actions into several trade rows without emitting another action.
class FillPlayer : public Player {
    std::uint64_t prior_events_ = 0;
    mutable std::vector<std::uint64_t> action_fills_;
    using Place = pineforge::order_machine::Ticket;
    struct Issue {
        std::string number, label;
    };
    std::map<std::uint64_t, Place> call_ids_;
    mutable std::map<Place, Issue> issued_;
    mutable Words opening_ids_;
    mutable std::string number_error_;

    void number_booked_actions() const {
        if (!stream_observe_actions_) return;
        const auto closed = source::OrderLinkTest::active(link_).closed;
        while (action_fills_.size() < stream_order_actions_.size()) {
            const auto& action = stream_order_actions_[action_fills_.size()];
            // The entry hook runs before the entry is appended. Any closes
            // already emitted by this same fill are not yet in the link's book.
            if (!action.is_entry && action.closed_trade_index >= closed) break;
            action_fills_.push_back(broker_fill_event_seq_);
        }
    }

    void check_number(const std::string& expected, const std::string& actual) const {
        if (expected != actual && number_error_.empty())
            number_error_ = "expected " + expected + ", got " + actual;
    }

    static std::string call_id(pineforge::order_machine::Ticket number) {
        return "Margin call " + std::to_string(number);
    }

    // Count issues independently of the broker, before cancellation or refusal.
    std::string margin_call_id(std::uint64_t number) const override {
        const auto actual = Player::margin_call_id(number);
        const auto expected = call_id(program().next_call + issued_.size() + spent_numbers_);
        check_number(expected, actual);
        const auto& orders = source::OrderLinkTest::active(link_).machine.orders();
        const auto first = std::find_if(orders.begin(), orders.end(),
            [](const auto& order) { return order.margin && !order.close; });
        if (first == orders.end()) throw NotPlayed("no queued order for " + expected);
        std::string label;
        link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
            if (row.place == first->place && row.family == source::PineOrderFamily::Margin)
                label = row.id;
            return true;
        });
        check_number("", label); // The waiting row has no id until its call is issued.
        if (!issued_.emplace(first->place, Issue{actual, label}).second)
            throw NotPlayed("second issue at place " + std::to_string(first->place));
        return actual;
    }

    // Split lots get later places, all before the next issue.
    const auto& issue_for(Place place) const {
        const auto past = issued_.upper_bound(place);
        if (past == issued_.begin())
            throw NotPlayed("no margin order issued at place " + std::to_string(place));
        return *std::prev(past);
    }

protected:
    Words applied_calls;
    std::vector<double> balances;

    const std::string& issued_number(Place place) const { return issue_for(place).second.number; }
    Words applied_numbers() const {
        Words numbers;
        for (const auto& call : call_ids_) numbers.push_back(issued_number(call.second));
        return numbers;
    }

private:
    void on_native_applied_event(const pineforge::native_order::ExecutionAppliedEvent& event,
                                 const pineforge::NativeDecisionContext&) override {
        number_booked_actions();
        if (event.definition->origin != pineforge::native_order::RequestOrigin::KernelLiquidation)
            return;
        const auto place = event.request().call_ordinal;
        const auto& issue = issue_for(place);
        if (event.handle().incarnation != place)
            throw NotPlayed("wrong request place for " + issue.second.number);
        check_number(issue.second.number, event.request().label);
        if (!call_ids_.emplace(broker_fill_event_seq_, issue.first).second)
            throw NotPlayed("duplicate margin fill for " + issue.second.number);
        applied_calls.push_back(event.request().label);
        balances.push_back(live_position_size());
        if (event.opened_units) {
            const auto id = position_entry_name();
            if (id != event.request().label)
                throw NotPlayed("expected the margin label on the applied lot, got " + id);
        }
    }

    // A standalone open has no applied events. Collect the preceding fill
    // before each new settlement and the last one at readout. Marking open
    // lots also asks for excursions but appends no actions.
    void source_stream_entry_comment(const pineforge::PyramidEntry& lot,
                                     std::string& text) const override {
        Player::source_stream_entry_comment(lot, text);
        number_booked_actions();
        opening_ids_.push_back(lot.entry_id);
    }

    pineforge::ClosedLotExcursion closed_lot_excursion(
            const pineforge::ClosedLotExcursionFacts&) const override {
        number_booked_actions();
        // The link writes the account's excursions after settlement.
        return {};
    }

    std::string comment(const Call& c) const override {
        if (std::isfinite(c.limit)) return c.name + (std::isfinite(c.stop) ? ":sl" : ":lim");
        return c.name + (std::isfinite(c.stop) ? ":stp" : ":mkt");
    }

    void send_exit(const Call& c, double percent) override {
        strategy_exit_with_leg_comments(c.id, c.from, c.limit, c.stop, c.trail_points,
            c.offset, c.trail_price, percent, c.name, c.qty, c.group, c.profit, c.loss,
            c.name + ":lim", c.name + ":stp", c.name + ":stp");
    }

protected:
    void calculation(std::size_t index, const Bar&) override {
        if (index != program().start || calculation_number() != 1) return;
        prior_events_ = broker_fill_event_seq_;
        stream_observe_actions_ = true;
    }

public:
    using Player::Player;

    void on_source_bar(const Bar& bar) override {
        Player::on_source_bar(bar);
        const auto issued = source::OrderLinkTest::active(link_).machine.state().margin_calls;
        check_number(call_id(program().next_call + issued_.size() + spent_numbers_), call_id(issued));
    }

    std::vector<Fill> fills() const {
        number_booked_actions();
        if (!number_error_.empty()) throw NotPlayed(number_error_);
        if (action_fills_.size() != stream_order_actions_.size())
            throw NotPlayed("expected a fill number for each of " +
                            std::to_string(stream_order_actions_.size()) + " actions, got " +
                            std::to_string(action_fills_.size()));
        const auto& p = program();
        std::vector<Fill> result;
        auto serial = prior_events_;
        std::size_t opened = 0;
        for (std::size_t i = 0; i < stream_order_actions_.size(); ++i) {
            const auto& action = stream_order_actions_[i];
            const auto number = action_fills_[i];
            const auto call = call_ids_.find(number);
            const bool margin = call != call_ids_.end();
            if (action.is_entry && opening_ids_.at(opened++) != action.order_id)
                throw NotPlayed("opening hook disagrees with " + action.order_id);
            if (!action.is_entry && margin != (trades_.at(action.closed_trade_index).close_cause
                    == pineforge::execution::CloseCause::Liquidation))
                throw NotPlayed("close cause disagrees with fill " + std::to_string(number));
            if (margin && action.order_id != issued_.at(call->second).number)
                throw NotPlayed("expected the margin label for " + issued_number(call->second) +
                                ", got " + action.order_id);
            if (margin && !action.is_entry && action.comment != "Margin call")
                throw NotPlayed("expected Margin call signal, got " + action.comment);
            // A standalone opening print has no applied-event journal. If
            // a liquidation opens a lot there, identify its issued order,
            // not just its comment (margin:860,870,894, fills column).
            const bool margin_order = margin ||
                (action.is_entry && action.comment == "Margin call" &&
                 std::any_of(issued_.begin(), issued_.end(), [&](const auto& issue) {
                     return issue.second.number == action.order_id;
                 }));
            auto name = margin_order ? "Margin" : label(action.comment, action.order_id);
            std::string kind = "mkt";
            if (const auto leg = name.find(':'); leg != std::string::npos) {
                kind = name.substr(leg + 1);
                name.resize(leg);
            }
            const int bar = action.bar_index - static_cast<int>(p.start);
            const double units = action.is_long == action.is_entry ? action.quantity : -action.quantity;
            const double price = action.price / p.price_tick;
            if (number == serial + 1) {
                result.push_back({bar, name, units, price, kind});
                serial = number;
            } else if (number == serial && !result.empty() && result.back().bar == bar &&
                       result.back().name == name && result.back().kind == kind &&
                       result.back().ticks == price && result.back().units * units > 0) {
                result.back().units += units;
            } else {
                throw NotPlayed("expected consistent parts of fill " + std::to_string(serial) +
                                " or its successor, got " + std::to_string(number));
            }
        }
        if (opened != opening_ids_.size())
            throw NotPlayed("opening actions " + std::to_string(opened) +
                            ", opening hooks " + std::to_string(opening_ids_.size()));
        const auto events = broker_fill_event_seq_ - prior_events_;
        if (result.size() != events)
            throw NotPlayed("expected fills " + std::to_string(events) + ", got " +
                            std::to_string(result.size()));
        return result;
    }
};

struct AccountProgram : Program {
    struct Holding {
        std::string id;
        pineforge::order_machine::Steps steps;
        double price;
    };
    Words seen;
    std::vector<Holding> held;

    std::map<std::string, std::string> account(const std::string& text) {
        std::map<std::string, std::string> settings;
        for (const auto& item : split(text, ';')) {
            const auto parts = split(item, '=');
            if (parts.size() != 2) invalid("one value per account field", item);
            if (parts[1].empty()) recording_fault("the recorded account field has no value", item);
            if (!settings.emplace(parts[0], parts[1]).second)
                recording_fault("the recording repeats an account field", item);
        }
        const auto get = [&](const std::string& key) -> const std::string& {
            const auto found = settings.find(key);
            if (found == settings.end()) recording_fault("the account lacks " + key, text);
            return found->second;
        };
        config.initial_capital = signed_number(get("capital"));
        config.margin_long = 100 * number<double>(get("long"));
        config.margin_short = 100 * number<double>(get("short"));
        config.slippage = number<int>(get("slippage"));
        quantity_step = number<double>(get("step"));
        price_tick = number<double>(get("tick"));
        point_value = number<double>(get("point"));
        if (!quantity_step || !price_tick || !point_value)
            recording_fault("the recorded step, tick or point value is zero", text);
        const auto fee = words(get("fee"));
        if (fee.size() != 2) invalid("commission kind and amount", get("fee"));
        using pineforge::CommissionType;
        CommissionType type;
        if (fee[0] == "percent") type = CommissionType::PERCENT;
        else if (fee[0] == "unit") type = CommissionType::CASH_PER_CONTRACT;
        else if (fee[0] == "order") type = CommissionType::CASH_PER_ORDER;
        else throw NotPlayed("unknown commission kind: " + fee[0]);
        config.commission_type = static_cast<int>(type);
        config.commission_value = number<double>(fee[1]);
        return settings;
    }

    void before(const std::string& ids, const std::string& lots) {
        if (ids != "-") {
            for (const auto& id : split(ids, ',')) {
                if (id.empty()) recording_fault("the recording has an empty earlier id", ids);
                seen.push_back(lot_id(id));
            }
        }
        if (lots == "-") return;
        for (const auto& lot : split(lots, ',')) {
            const auto pair = split(lot, ':');
            if (pair.size() != 2 || pair[0].empty()) invalid("id:signed units@tick", lot);
            const auto trade = split(pair[1], '@');
            if (trade.size() != 2 || trade[0].find_first_of("+-") != 0)
                invalid("signed units@tick", lot);
            const double units = signed_number(trade[0]);
            if (!pineforge::order_action::on_quantity_grid(units, quantity_step))
                invalid("nonzero holding on the quantity step", lot);
            const auto steps = std::llround(units / quantity_step);
            if (!held.empty() && (steps > 0) != (held.front().steps > 0))
                recording_fault("the recording carries lots on both sides", lots);
            const auto id = lot_id(pair[0]);
            if (std::find(seen.begin(), seen.end(), id) == seen.end()) seen.push_back(id);
            held.push_back({id, steps, number<double>(trade[1]) * price_tick});
        }
    }
};

class AccountPlayer : public FillPlayer {
    const AccountProgram& p_;

    // At the first calculation the close is already the current price.
    // Restore prior ids without trades, and carry the lots into all three
    // books at their booked prices. No new order, admission or entry fee.
    void restore_holdings(const Bar& bar) {
        auto& active = source::OrderLinkTest::active(link_);
        auto saved = active.machine.snapshot();
        auto& orders = saved.broker;
        auto money = active.account.state();
        orders.seen = p_.seen;
        orders.margin_calls = p_.next_call;
        for (const auto& lot : p_.held) {
            const auto ticket = ++orders.tail;
            const auto opening = ++active.last_opening;
            const auto size = std::abs(lot.steps);
            const double units = pineforge::order_action::step_units(lot.steps, p_.quantity_step);
            const pineforge::execution::Fill fill{lot.price, lot.id, {}, opening, 0.0};
            const auto result = settle_native_execution_at(
                pineforge::order_action::Transact{units}, fill,
                {bar.timestamp, 0, std::nullopt, active.rate});
            if (result.status != pineforge::execution::Status::Applied ||
                result.opened_lot_incarnation != opening || result.closed_units != 0)
                throw NotPlayed("expected carried lot " + lot.id + " " + value(units) +
                                ", got " + value(result.opened_units) + " opened");
            orders.lots.push_back({ticket, lot.id, lot.steps, size, lot.price, {}});
            money.lots.push_back({ticket, lot.steps, lot.price, 0});
            const auto place = active.entry_lots.size() + 1;
            active.entry_lots.push_back({ticket, opening, size, place});
            active.openings.set(ticket, {opening, place, true});
        }
        active.machine.restore(std::move(saved));
        active.account.restore(std::move(money));
        active.machine.start();
        const auto actual = native_open_lots(bar.close);
        if (actual.size() != p_.held.size())
            throw NotPlayed("expected " + std::to_string(p_.held.size()) + " carried lots, got " +
                            std::to_string(actual.size()));
        for (std::size_t i = 0; i < actual.size(); ++i) {
            const auto& a = actual[i];
            const auto& lot = p_.held[i];
            const auto units = pineforge::order_action::step_units(lot.steps, p_.quantity_step);
            if (a.entry_label != lot.id || a.entry_price != lot.price ||
                a.signed_units != units || a.entry_commission != 0)
                throw NotPlayed("expected " + lot.id + ":" + value(units) + "@" +
                                value(lot.price) + " fee 0, got " + a.entry_label + ":" +
                                value(a.signed_units) + "@" + value(a.entry_price) +
                                " fee " + value(a.entry_commission));
        }
    }

protected:
    void calculation(std::size_t index, const Bar& bar) override {
        if (!index && calculation_number() == 1 && !p_.start) restore_holdings(bar);
        FillPlayer::calculation(index, bar);
    }

public:
    explicit AccountPlayer(const AccountProgram& p) : FillPlayer(p), p_(p) {}
};

// Keep separate pieces even if a call closed the same opener twice.
struct Result {
    Words trades;
    double open = 0;
    int direction = 0;

    void add(const std::string& opener, const std::string& closer, double qty, int side) {
        trades.push_back(opener + ">" + closer + ":" + value(qty));
        if (closer == "Z") {
            open += qty;
            if (side) direction = side;
        }
    }
};

inline Result recorded(const Program& p, const std::string& text) {
    std::map<std::string, int> sides;
    for (const auto& calls : p.script) {
        for (const auto& c : calls) {
            if (c.kind == Kind::Cancel || c.kind == Kind::CancelAll || c.name == "history") continue;
            // A close or exit can itself open a lot. Its side depends
            // on the holding, not on the side used to quote an exit.
            sides[c.name] = c.kind == Kind::Order || c.kind == Kind::Entry ? (c.buy ? 1 : -1) : 0;
        }
    }
    Result result;
    for (const auto& trade : words(text)) {
        const auto parts = split(trade, ':');
        const auto pair = split(parts.front(), '>');
        if (parts.size() != 2 || pair.size() != 2 || !sides.count(pair[0]) ||
            (pair[1] != "Z" && (!sides.count(pair[1]) || pair[1].front() == 'S')))
            invalid("opener>closer:units", trade);
        const double qty = number<double>(parts[1]);
        if (!qty) recording_fault("the recorded trade has zero units", trade);
        result.add(pair[0], pair[1], qty, sides.at(pair[0]));
    }
    return result;
}

struct Difference {
    std::string column, recorded, played;
    std::string counts{};
};

inline std::string describe(const std::string& trade) { return trade; }

template<class T, class Equal = std::equal_to<T>>
Difference first_fill(const std::vector<T>& expected, const std::vector<T>& actual,
                      const std::string& field = "fill", Equal equal = {}) {
    const auto first = std::mismatch(expected.begin(), expected.end(), actual.begin(), actual.end(),
                                     equal);
    if (first.first == expected.end() && first.second == actual.end()) return {};
    return {field + "[" + std::to_string(first.first - expected.begin()) + "]",
            first.first == expected.end() ? "<end>" : describe(*first.first),
            first.second == actual.end() ? "<end>" : describe(*first.second),
            " | " + field + "s recorded " + std::to_string(expected.size()) +
            ", played " + std::to_string(actual.size())};
}

template<class Print>
Difference compare(const Program& p, Player& host, Result expected, Print& print) {
    Result actual;
    double signed_units = 0;
    print.capture([&](auto& out) {
        out.played.trades.emplace();
        out.played.position(host);
    });
    for (int i = static_cast<int>(p.history); i < host.report_trade_count(); ++i) {
        const auto t = host.get_report_trade(i);
        const auto opener = label(t.entry_comment, t.entry_id);
        const auto closer = t.open_at_end ? "Z" : label(t.exit_comment, t.exit_id);
        print.capture([&](auto& out) { out.played.host_trade(t, opener, closer, t.open_at_end); });
        actual.add(opener, closer, t.qty, t.is_long ? 1 : -1);
        if (t.open_at_end) signed_units += t.is_long ? t.qty : -t.qty;
    }
    // These tables give trade pieces, not execution order. Compare the
    // same sorted pieces as before, retaining duplicate cuts of a lot.
    std::sort(expected.trades.begin(), expected.trades.end());
    std::sort(actual.trades.begin(), actual.trades.end());
    auto diff = first_fill(expected.trades, actual.trades);
    if (!diff.column.empty()) return diff;
    const double live = host.live_position_size();
    // Z gives the units. With only close or exit openers the recording
    // has no explicit sign; the open rows must still agree with the host.
    const double position = expected.direction ? expected.direction * expected.open : expected.open;
    const double observed = expected.direction ? live : std::abs(live);
    if (!(std::abs(position - observed) < 1e-9 && std::abs(live - signed_units) < 1e-9))
        return {"open position", value(position), value(live) + " (open rows " + value(signed_units) + ")"};
    return {};
}

struct Counts : order_words::TableCounts {
    std::size_t completed = 0;
    std::size_t open = 0, positions_only = 0;
    static constexpr std::size_t limit = 50;
    struct Wording { std::size_t programs = 0, equal = 0, different = 0; };
    std::map<std::string, Wording> decides;

    // A failed reader or replay counts as different but did not finish.
    // Keep completion and open counts separate from the table verdict.
    void print_positions(const std::string& name) const {
        std::cout << name << ": programs read " << read << ", played " << completed
                  << ", equal " << equal << ", different " << different
                  << ", not played " << read - completed - open
                  << ", open " << open << ", positions only " << positions_only << '\n';
        for (const auto& [word, n] : decides)
            std::cout << name << " decides " << word << ": programs " << n.programs
                      << ", equal " << n.equal << ", different " << n.different << '\n';
        if (completed - equal > limit)
            std::cout << name << ": " << completed - equal - limit << " more differences\n";
    }
};

inline std::string identity(const Words& row) {
    return row[0] + " " + row[1] + " n=" + row[2];
}

struct Row {
    const Words& header;
    const Words& fields;

    bool has(const std::string& name) const {
        return std::find(header.begin(), header.end(), name) != header.end();
    }
    const std::string& operator[](const std::string& name) const {
        const auto it = std::find(header.begin(), header.end(), name);
        if (it == header.end()) invalid("column", name);
        return fields.at(it - header.begin());
    }
    std::string identity() const {
        return (*this)["set"] + (has("test") ? " " + (*this)["test"] : "") +
               " n=" + (*this)["n"];
    }

    // The trade and margin formats check their fixed header before use.
    operator const Words&() const { return fields; }
};

// Only setup and calls identify the same experiment. Match each row
// once, even if several copies arrive before the other close rule.
class Pairs {
    struct Member {
        std::string id, verdict;
    };
    struct Waiting {
        std::deque<Member> fifo, any;
    };
    std::map<Words, Waiting> pending_;
    std::size_t count_ = 0;
    const Words& header_;
public:
    explicit Pairs(const Words& header) : header_(header) {}

    void add(Words setup, const std::string& rule, const Words& row, const std::string& verdict) {
        if (rule != "FIFO" && rule != "ANY") return;
        auto& waiting = pending_[std::move(setup)];
        (rule == "ANY" ? waiting.any : waiting.fifo).push_back({Row{header_, row}.identity(), verdict});
        if (waiting.fifo.empty() || waiting.any.empty()) return;
        const auto& fifo = waiting.fifo.front();
        const auto& any = waiting.any.front();
        ++count_;
        if (fifo.verdict != "equal" || any.verdict != "equal")
            std::cout << "PAIR FIFO " << fifo.id << " " << fifo.verdict
                      << " | ANY " << any.id << " " << any.verdict << '\n';
        waiting.fifo.pop_front();
        waiting.any.pop_front();
    }

    std::size_t count() const { return count_; }
};

inline bool read_line(std::istream& input, std::string& line) {
    if (!std::getline(input, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

// The last column can be absent. Only a present one can have a field
// after it. Check row width against the header before adding a default.
struct Header {
    const char* required;
    const char* last;
    const char* fallback;
    const char* extension = "";
    const char* after_last = nullptr;

    const char* read(Words names) const {
        if (after_last && names.size() >= 2 && names.back() == after_last &&
            names[names.size() - 2] == last)
            names.pop_back();
        const bool present = names.back() == last;
        if (present) names.pop_back();
        const auto prefix = order_words::join(names, "\t");
        if (prefix != required && prefix != std::string(required) + extension)
            invalid(std::string(required) + " with optional '" + last + "'", prefix);
        return present ? nullptr : fallback;
    }
};

// Only the short program table has a companion chart. Other formats
// supply their own bars and can prepend setup for recorded seed prices.
template<class Format>
struct TableInput {
    using Print = trade_print::Row;
    bool load(const std::string&) { return true; }
    auto program(const Row& row, Print&, const order_words::SeedPrices& seeds, std::size_t line) const {
        auto p = Format::program(row);
        p.price_seeds(seeds, line);
        return p;
    }
};

template<class Format>
bool table(std::istream& input, const std::string& name, bool required, const char* output = nullptr,
           const order_words::SeedPrices& seeds = {}) {
    std::string line;
    read_line(input, line);
    const auto header = split(line, '\t');
    const auto columns = header.size();
    const bool positions = Row{header, header}.has("positions");
    const char* fallback = nullptr;
    try {
        fallback = Format::header.read(header);
    } catch (const std::invalid_argument& error) {
        std::cout << (line.empty() ? "NOT COMPARED " : "FAIL ") << name << ":1: "
                  << error.what() << '\n';
        return false;
    }
    Counts counts;
    if (!counts.load_ceiling(name)) return false;
    TableInput<Format> source;
    if (!required && !Row{header, header}.has("bars") && !source.load(name)) return false;
    Pairs pairs(header);
    while (read_line(input, line)) {
        ++counts.read;
        auto fields = split(line, '\t');
        const auto width = fields.size();
        const Row row{header, fields};
        const auto recording = positions && width == columns ? row.identity() :
                               order_words::recording_name(fields, counts.read + 1);
        const auto where = name + ":" + std::to_string(counts.read + 1);
        const auto wordings = positions && width == columns ? words(row["decides"]) : Words{};
        for (const auto& word : wordings) ++counts.decides[word].programs;
        std::string verdict = "not played";
        typename TableInput<Format>::Print print(Format::test, name, "link", counts.read + 1, &fields, output);
        try {
            order_words::check_fields(fields, header);
            if (positions && row["note"] == "open") {
                ++counts.open;
                counts.not_compared(where, recording, "open recording");
                continue;
            }
            if (fallback) fields.emplace_back(fallback);
            auto p = source.program(row, print, seeds, counts.read + 1);
            auto expected = Format::recording(p, row);
            print.capture([&](auto& out) {
                Format::print_recording(out, p, row, expected);
                order_words::entry_prices(out.recorded, seeds.on_line(counts.read + 1));
            });
            Difference diff;
            try {
                typename Format::Host host(p);
                host.play();
                print.status = "played";
                diff = compare(p, host, std::move(expected), print);
                ++counts.completed;
                counts.compared(name, recording);
            } catch (const std::exception& error) {
                print.status = "incomplete";
                print.capture([](auto& out) { out.played.trades.reset(); });
                print.error(error.what());
                // The recording was readable. A failed play is a difference
                // and still leaves the external table incomplete.
                diff = {"replay " + where, "complete result", error.what()};
            }
            if (diff.column.empty()) {
                ++counts.equal;
                for (const auto& word : wordings) ++counts.decides[word].equal;
                verdict = "equal";
                print.grade = "equal";
            } else {
                ++counts.different;
                for (const auto& word : wordings) ++counts.decides[word].different;
                if (diff.column.find("position[") == 0) ++counts.positions_only;
                verdict = "different";
                print.grade = "different";
                print.capture([&](auto& out) {
                    if (out.reason.empty()) out.reason = diff.column;
                });
                std::cout << "FAIL " << where << " " << recording << " " << diff.column;
                if (!positions || counts.completed - counts.equal <= Counts::limit || diff.counts.empty())
                    std::cout << " | recorded " << diff.recorded << " | played " << diff.played
                              << diff.counts;
                std::cout << '\n';
            }
        } catch (const order_words::InvalidRecording& error) {
            print.error(error.what());
            counts.not_compared(where, recording, error.what());
        } catch (const std::exception& error) {
            verdict = "different";
            print.grade = "different";
            print.error(error.what());
            counts.failed(where, recording, error);
            for (const auto& word : wordings) ++counts.decides[word].different;
        }
        if constexpr (Format::has_close_rule) {
            if (!positions && width == columns) Format::pair(pairs, row, verdict);
        }
    }
    if (input.bad() || !input.eof() || !counts.read) {
        std::cout << "NOT COMPARED " << name << ": expected a complete nonempty table, got "
                  << counts.read << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    if (positions) counts.print_positions(name);
    if constexpr (Format::has_close_rule)
        if (!positions) std::cout << name << ": close-rule pairs " << pairs.count() << '\n';
    return counts.summary(name) && counts.completed == counts.read &&
           ((!required && !positions) || counts.equal == counts.read);
}

template<class Format>
bool table(std::ifstream& input, const std::string& path, bool required, const char* output = nullptr) {
    order_words::SeedPrices seeds;
    return seeds.load(path) && table<Format>(input, path, required, output, seeds);
}

template<class Format, std::size_t N>
int replay(const Table (&tables)[N], const char* variable) {
    bool good = true;
    const auto output = trade_print::output();
    for (const auto& data : tables) {
        std::istringstream input(data.text);
        if (!table<Format>(input, data.name, true, output)) good = false;
    }
    if (const char* paths = std::getenv(variable); paths && *paths) {
        for (const auto& path : split(paths, ':')) {
            std::ifstream input(path);
            if (!table<Format>(input, path, false, output)) good = false;
        }
    }
    return good ? 0 : 1;
}

} // namespace order_link_replay
