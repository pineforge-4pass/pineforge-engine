// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "order_words.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace order_link_replay {
using order_words::Words;
using order_words::close_key;
using order_words::invalid;
using order_words::number;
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

    void size(const std::string& wish) {
        if (wish == "half") percent = 50;
        else if (wish == "quarter") percent = 25;
        else if (wish != "all") qty = number<double>(wish);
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
        if (!std::isnan(price)) invalid("one price per leg", word);
        const auto distance = word.substr(3);
        const double base = std::isfinite(level) ? level : fixed ? first : close;
        const double past = distance == "far" ? -base * (fixed ? 0.04 : 0.05)
                          : fixed && distance.empty() ? (later ? -base * 0.002 : 0)
                          : fixed && distance == "1" ? base * 0.008
                          : fixed && distance == "2" ? base * 0.01
                          : number<double>(distance);
        price = base + (call.buy == stop ? -past : past);
        if (later && fixed && distance.empty()) {
            if (std::isfinite(target) && price != target) invalid("one later level", word);
            target = price;
        }
    }
};

inline std::string lot_id(const std::string& id) {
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
    if (!call.qty) invalid("positive lot", lot);
    return call;
}

struct Reader {
    Prices prices;
    std::map<std::string, std::uint64_t> sites;
    int last_line = 0;

    std::uint64_t site(const std::string& line) {
        if (line.compare(0, 4, "line") == 0 && line.size() > 4 &&
            line.find_first_not_of("0123456789", 4) == std::string::npos) {
            const int n = number<int>(line.substr(4));
            if (n == 0) invalid("close line starting at one", line);
            last_line = std::max(last_line, n);
            return n;
        }
        // Earlier tables also have symbolic sites, such as Q and lineQ.
        return sites.emplace(line, (std::uint64_t{1} << 32) + sites.size()).first->second;
    }

    template<class SetPrices>
    Call parse(const std::string& word, const std::string& name, SetPrices set_prices,
               bool named = false) {
        const auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end()) invalid("call", word);
        if (word == "cancel_all") return {Kind::CancelAll, name, {}};
        if (word == "close_all") return {Kind::CloseAll, name, close_key("all")};
        if (w[0] == "cancel" && w.size() == 2) return {Kind::Cancel, name, lot_id(w[1])};
        if (w[0] == "cancel_close" && w.size() == 2)
            return {Kind::Cancel, name, close_key(w[1])};
        if (w[0] == "close" && w.size() == 4) {
            Call call{Kind::Close, name, lot_id(w[1])};
            call.size(w[2]);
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
            const auto pair = split(w.back(), '=');
            if (pair.size() != 2 || pair[1].empty()) invalid("group", w.back());
            if (pair[0] == "cancel" && !exit) call.group_kind = 1;
            else if (pair[0] == "reduce") call.group_kind = 2;
            else invalid(exit ? "reduce group" : "cancel or reduce group", w.back());
            call.group = pair[1];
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

struct Program {
    source::PineStrategyConfig config;
    std::vector<Bar> bars;
    std::vector<Calls> script;
    Words close_all_names;
    std::size_t history = 0, start = 0;
    int last_line = 0;

    // close_all is the only order without a comment argument. Its fill
    // uses the calling close or the following open. Under ANY the call
    // can also cover a later lot. A repeated FIFO call can leave the
    // previous order standing; the order column names that order.
    void name_closes(const std::string& orders) {
        const auto standing = words(orders);
        close_all_names.resize(script.size());
        std::string name;
        for (std::size_t i = start; i < script.size(); ++i) {
            if (!config.close_entries_rule_any) name.clear();
            for (const auto& c : script[i]) {
                if (c.kind == Kind::CancelAll ||
                    (c.kind == Kind::Cancel && c.id == close_key("all"))) name.clear();
                if (c.kind != Kind::CloseAll) continue;
                if (name.empty() || config.close_entries_rule_any ||
                    std::any_of(standing.begin(), standing.end(), [&](const std::string& order) {
                        return order.find(c.name + ":") == 0;
                    })) name = c.name;
            }
            const auto fill = i + (config.process_orders_on_close ? 0 : 1);
            if (fill < script.size()) close_all_names[fill] = name;
        }
    }

    std::string label(const std::string& comment, const std::string& id, int bar) const {
        if (id == close_key("all") || id == "__pine_close_all" ||
            (comment.empty() && (id.empty() || id == "__close__"))) {
            if (bar >= 0 && static_cast<std::size_t>(bar) < close_all_names.size() &&
                !close_all_names[bar].empty()) return close_all_names[bar];
        }
        return comment.empty() ? "unnamed(" + id + ")" : comment;
    }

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

    void prepend_setup() {
        const auto first = bars.front();
        bars.insert(bars.begin(), start, point(first.open, first.timestamp));
        for (std::size_t i = 0; i < start; ++i)
            bars[i].timestamp -= static_cast<std::int64_t>(start - i) * interval;
    }

    Program() = default;

    Program(const Words& row, bool has_bars) {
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
                if (id.empty()) invalid("earlier id", row[13]);
                remember(lot_id(id));
            }
        }
        std::size_t lots = 0;
        for (const auto& lot : words(row[5]))
            script.push_back({seed(lot, "S" + std::to_string(++lots))});
        start = script.size();

        // A single calculation has a preceding bar for resting calls.
        // A level series and a five-bar series start on the first call.
        const std::size_t prior = five || level ? 0 : 1;
        const auto rounds = split(row[7], '|');
        if (rounds.size() != (five ? 5U : 1U)) invalid("one list per calculation", row[7]);
        if (has_bars) {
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
        const double target = level && when != "level" ? number<double>(when.substr(6)) : omitted;
        Reader reader{{bars[prior].close, target, later}, {}};
        if (prior) script.push_back(reader.list(row[6], "R", bars.front().close));
        else if (row[6] != "-") invalid("no preceding calls for " + when, row[6]);
        for (std::size_t i = 0; i < rounds.size(); ++i) {
            const auto prefix = five ? std::string(1, "abcde"[i]) : "";
            script.push_back(reader.list(rounds[i], prefix, bars[i + prior].close));
        }
        last_line = reader.last_line;
        if (later) {
            if (!std::isfinite(reader.prices.target)) invalid("later price", row[7]);
            bars.back() = point(reader.prices.target, bars.back().timestamp);
            if (repeat) script.resize(start + bars.size() - 1, script.back());
        }
        script.resize(start + bars.size());
        name_closes(row[9]);
        prepend_setup();
    }
};

class Player : public source::PineStrategyHost {
    const Program& program_;
    std::size_t next_ = 0;
    std::string problem_;

    void send(const Call& c) {
        switch (c.kind) {
        case Kind::Entry:
            strategy_entry(c.id, c.buy, c.limit, c.stop, c.qty, c.name, c.group, c.group_kind);
            break;
        case Kind::Order:
            strategy_order(c.id, c.buy, c.qty, c.limit, c.stop, c.group, c.group_kind, c.name);
            break;
        case Kind::Close:
            strategy_close(c.id, c.name, c.qty, c.percent, false, c.site);
            break;
        case Kind::CloseAll:
            strategy_close_all();
            observe_close_all(c.name);
            break;
        case Kind::Exit:
            send_exit(c, std::isnan(c.percent) ? 100 : c.percent);
            break;
        case Kind::Cancel:
            strategy_cancel(c.id);
            break;
        case Kind::CancelAll:
            strategy_cancel_all();
            break;
        }
    }

    void check_start(double mark) {
        const auto& p = program_;
        const auto open = native_open_lots(mark);
        const auto expected = p.start - 2 * p.history;
        if (closed_trade_count() != p.history || open.size() != expected) {
            problem_ = "expected earlier trades " + std::to_string(p.history) +
                ", open lots " + std::to_string(expected) + "; got " +
                std::to_string(closed_trade_count()) + ", " + std::to_string(open.size());
            return;
        }
        for (std::size_t i = 0; i < open.size(); ++i) {
            const auto& lot = p.script[2 * p.history + i].front();
            const auto qty = lot.buy ? lot.qty : -lot.qty;
            if (open[i].entry_label != lot.id || open[i].entry_comment != lot.name ||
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
    std::size_t sent_bars() const { return next_; }
    virtual void observe_close_all(const std::string&) {}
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
        if (next_ >= program_.script.size() || pine_bar_index() != static_cast<int>(next_)) {
            problem_ = "expected bar " + std::to_string(next_) + ", got " +
                       std::to_string(pine_bar_index());
            return;
        }
        if (next_ == program_.start) check_start(bar.close);
        if (!problem_.empty()) return;
        // The link numbers sites in first-use order. Visit the numbered
        // lines while still flat, before even the first seed order. A
        // close with no held lot has nothing to close and cannot wait.
        if (!next_) {
            for (int i = 0; i < program_.last_line; ++i)
                strategy_close("unheld", {}, omitted, omitted, false, i + 1);
        }
        for (const auto& call : program_.script[next_]) send(call);
        ++next_;
    }

    void play() {
        if (!source::order_machine_decides)
            throw NotPlayed("expected order machine enabled, got disabled");
        pineforge::SymInfo symbol;
        symbol.type = "metal";
        symbol.mintick = tick;
        symbol.qty_step = step;
        const int count = static_cast<int>(program_.bars.size());
        run(program_.bars.data(), count, "15", "15", {}, symbol);
        if (!problem_.empty()) throw NotPlayed(problem_);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count ||
            next_ != program_.bars.size()) {
            std::ostringstream error;
            error << "expected status 0, error '', " << count << " bars and calculations; got "
                  << last_run_status() << ", '" << last_error() << "', "
                  << script_bars_processed() << " bars, " << next_ << " calculations";
            throw NotPlayed(error.str());
        }
    }
};

inline std::string value(double n) {
    std::ostringstream text;
    text << std::setprecision(12) << n;
    return text.str();
}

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

    std::string list() {
        std::sort(trades.begin(), trades.end());
        return order_words::join(trades);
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
        if (!qty) invalid("positive trade", trade);
        result.add(pair[0], pair[1], qty, sides.at(pair[0]));
    }
    return result;
}

struct Difference {
    std::string column, recorded, played;
};

inline Difference compare(const Program& p, Player& host, Result expected) {
    Result actual;
    double signed_units = 0;
    for (int i = static_cast<int>(p.history); i < host.report_trade_count(); ++i) {
        const auto t = host.get_report_trade(i);
        const auto opener = p.label(t.entry_comment, t.entry_id, t.entry_bar_index);
        const auto closer = t.open_at_end ? "Z" : p.label(t.exit_comment, t.exit_id, t.exit_bar_index);
        actual.add(opener, closer, t.qty, t.is_long ? 1 : -1);
        if (t.open_at_end) signed_units += t.is_long ? t.qty : -t.qty;
    }
    const auto want = expected.list(), got = actual.list();
    if (want != got) return {"trades", want, got};
    const double live = host.live_position_size();
    // Z gives the units. With only close or exit openers the recording
    // has no explicit sign; the open rows must still agree with the host.
    const double position = expected.direction ? expected.direction * expected.open : expected.open;
    const double observed = expected.direction ? live : std::abs(live);
    if (!(std::abs(position - observed) < 1e-9 && std::abs(live - signed_units) < 1e-9))
        return {"open position", value(position), value(live) + " (open rows " + value(signed_units) + ")"};
    return {};
}

struct Counts {
    std::size_t read = 0, equal = 0, different = 0, unreadable = 0;
    std::map<std::string, std::size_t> reasons;

    void print(const std::string& name) const {
        const auto played = equal + different;
        std::cout << name << ": programs read " << read << ", played " << played
                  << ", equal " << equal << ", different " << different
                  << ", not played " << read - played << '\n';
        if (unreadable) std::cout << "  NOT COMPARED " << unreadable << ": unreadable input\n";
        for (const auto& reason : reasons)
            std::cout << "  NOT COMPARED " << reason.second << ": " << reason.first << '\n';
    }
};

inline bool read_line(std::istream& input, std::string& line) {
    if (!std::getline(input, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

template<class Format>
bool table(std::istream& input, const std::string& name, bool required, int& details) {
    std::string line;
    const auto columns = read_line(input, line) ? Format::columns(line) : 0U;
    if (!columns) {
        std::cout << "NOT COMPARED " << name << ": expected " << Format::header
                  << ", got '" << line << "'\n";
        return false;
    }
    Counts counts;
    while (read_line(input, line)) {
        ++counts.read;
        const auto row = split(line, '\t');
        try {
            if (row.size() != columns || std::find(row.begin(), row.end(), "") != row.end())
                invalid(std::to_string(columns) + " nonempty fields", line);
            number<int>(row[2]);
            const auto p = Format::program(row);
            auto expected = Format::recording(p, row);
            Difference diff;
            try {
                typename Format::Host host(p);
                host.play();
                diff = compare(p, host, std::move(expected));
            } catch (const std::exception& error) {
                throw NotPlayed(error.what());
            }
            if (diff.column.empty()) {
                ++counts.equal;
            } else {
                ++counts.different;
                if (details < 20) {
                    ++details;
                    std::cout << "FAIL " << row[0] << " n=" << row[2] << " " << diff.column
                              << " | recorded " << diff.recorded << " | played " << diff.played << '\n';
                }
            }
        } catch (const NotPlayed& error) {
            ++counts.reasons[error.what()];
        } catch (const std::invalid_argument& error) {
            ++counts.unreadable;
            std::cout << "NOT COMPARED " << name << ':' << counts.read + 1 << ": "
                      << error.what() << '\n';
        }
    }
    if (input.bad() || !input.eof() || !counts.read) {
        std::cout << "NOT COMPARED " << name << ": expected a complete nonempty table, got "
                  << counts.read << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    counts.print(name);
    return !counts.unreadable && (!required || counts.equal == counts.read);
}

template<class Format, std::size_t N>
int replay(const Table (&tables)[N], const char* variable) {
    int details = 0;
    bool good = true;
    for (const auto& data : tables) {
        std::istringstream input(data.text);
        if (!table<Format>(input, data.name, true, details)) good = false;
    }
    if (const char* paths = std::getenv(variable); paths && *paths) {
        for (const auto& path : split(paths, ':')) {
            std::ifstream input(path);
            if (!table<Format>(input, path, false, details)) good = false;
        }
    }
    return good ? 0 : 1;
}

} // namespace order_link_replay
