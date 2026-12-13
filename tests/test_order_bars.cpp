#include "order_words.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace order_words;
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

struct Program {
    std::string cap, rule, before, calls, bars, fills;
};

const Program programs[] = {
// Recorded on TradingView in December 2026. All prices of a program have been moved by one constant.
#include "order_bar_programs.inc"
};

constexpr double step = 0.01;

QuantityIntent wish(const std::string& text) {
    if (text == "all") return QuantityIntent::all();
    if (text == "half") return QuantityIntent::fraction(1, 2);
    if (text == "quarter") return QuantityIntent::fraction(1, 4);
    const auto units = number<double>(text);
    return units > 0 && pineforge::order_action::asked_step_count(units, step) == 0
        ? QuantityIntent::all() : QuantityIntent::units(units);
}

std::string close_key(const std::string& line) {
    if (line == "all") return "Close position order";
    if (line.compare(0, 4, "line") != 0) invalid("close line", line);
    const auto n = number<int>(line.substr(4));
    if (!n) invalid("line starting at one", line);
    return "Close entry(s) order strategy.close_" + std::to_string(n - 1);
}

Group group_of(const std::string& word) {
    const auto pair = split(word, '=');
    if (pair.size() != 2 || pair[1].empty()) invalid("group", word);
    if (pair[0] == "cancel") return {Group::Cancel, pair[1]};
    if (pair[0] == "reduce") return {Group::Reduce, pair[1]};
    invalid("cancel or reduce group", word);
}

std::vector<Leg> prices(const std::string& word, bool exit, std::size_t text) {
    if (!exit && word == "mkt") return {{Price::Market}};
    std::vector<Leg> legs;
    std::optional<double> offset;
    for (const auto& term : split(word, '+')) {
        const auto pair = split(term, '=');
        if (pair.size() != 2) invalid("price and value", term);
        const auto& name = pair[0];
        const auto value = number<double>(pair[1]);
        if (exit && name == "offset" && !offset) {
            offset = value;
            continue;
        }
        Leg leg;
        leg.level = value;
        leg.text = text;
        if (name == "lim") leg.kind = Price::Limit;
        else if (name == "stp") leg.kind = Price::Stop;
        else if (exit && name == "start") leg.kind = Price::Trail;
        else {
            leg.from_opening = true;
            if (exit && name == "profit") leg.kind = Price::Limit;
            else if (exit && name == "loss") leg.kind = Price::Stop;
            else if (exit && name == "start_ticks") leg.kind = Price::Trail;
            else invalid("price", term);
        }
        for (const auto& old : legs)
            if (old.kind == leg.kind) invalid("one price per leg", word);
        legs.push_back(leg);
    }
    for (auto& leg : legs) {
        if (leg.kind != Price::Trail) continue;
        if (!offset) invalid("trail offset", word);
        leg.offset = *offset;
        offset.reset();
    }
    if (offset) invalid("trail start", word);
    return legs;
}

Price order_price(const std::vector<Leg>& legs) {
    if (legs.size() == 1) return {legs[0].kind, legs[0].level};
    const auto stop = legs[0].kind == Price::Stop ? 0 : 1;
    return {Price::StopLimit, legs[stop].level, legs[1 - stop].level};
}

std::string kind(Price::Kind price) {
    if (price == Price::Market) return "mkt";
    if (price == Price::Limit) return "lim";
    if (price == Price::StopLimit) return "sl";
    return "stp"; // includes a trail
}

std::string amount(Steps steps) {
    auto digits = std::to_string(steps);
    const auto start = steps < 0 ? 1U : 0U;
    while (digits.size() < start + 3) digits.insert(start, 1, '0');
    digits.insert(digits.size() - 2, 1, '.');
    while (digits.back() == '0') digits.pop_back();
    if (digits.back() == '.') digits.pop_back();
    return digits;
}

struct Result {
    std::string fills, position;
};

class Player : public Host {
    struct Sent {
        std::string name;
        Words kinds;
    };

    Machine machine_{{step, 1}, lot_rank};
    std::size_t cap_, bar_ = 0;
    bool any_;
    Words calls_, fills_;
    std::vector<Sent> sent_;
    std::map<std::string, std::size_t> texts_;

    void send(const std::string& token) {
        const auto equal = token.find('=');
        if (!equal || equal == std::string::npos) invalid("name=call", token);
        const auto name = token.substr(0, equal);
        const auto word = token.substr(equal + 1);
        const auto w = split(word, ':');
        if (std::find(w.begin(), w.end(), "") != w.end()) invalid("call", token);
        if (w[0] == "cancel" && w.size() == 2) return machine_.cancel(w[1]);
        if (w[0] == "cancel_close" && w.size() == 2) return machine_.cancel(close_key(w[1]));

        const auto ref = sent_.size();
        const auto text = texts_.emplace(name, ref + 1).first->second;
        sent_.push_back({name, {}});
        auto& kinds = sent_.back().kinds;
        const bool all = word == "close_all";
        if (all || (w[0] == "close" && w.size() == 4)) {
            const auto key = close_key(all ? "all" : w[3]);
            const Scope scope{all ? "" : w[1]};
            const auto size = all ? QuantityIntent::all() : wish(w[2]);
            const Call call{key, key, 3, ref, From::NextPoint, {}, text};
            kinds.push_back("mkt");
            if (!any_) return machine_.close(call, scope, size);
            const auto& lots = machine_.lots();
            if (std::none_of(lots.begin(), lots.end(),
                             [&](const Lot& lot) { return scope.includes(lot.id); })) return;
            return machine_.exit(call, scope, size, {{Price::Market, 0, false, 0, text}});
        }

        const bool entry = w[0] == "entry";
        const bool exit = w[0] == "exit";
        const std::size_t fields = exit ? 6 : 5;
        if ((!entry && !exit && w[0] != "order") || (w.size() != fields && w.size() != fields + 1))
            invalid("entry, order or exit", word);
        const auto group = w.size() == fields ? Group{} : group_of(w.back());
        const std::uint8_t function = exit ? 4 : entry ? 1 : 2;
        const Call call{w[1], w[1], function, ref, From::NextPoint, group, text};
        const auto side = side_of(w[exit ? 4 : 2]);
        auto legs = prices(w[fields - 1], exit, text);
        if (exit) {
            for (const auto& leg : legs) kinds.push_back(kind(leg.kind));
            return machine_.exit(call, {w[2] == "*" ? "" : w[2]}, wish(w[3]), std::move(legs));
        }
        const auto price = order_price(legs);
        kinds.push_back(kind(price.kind));
        const auto units = number<double>(w[3]);
        if (entry) machine_.entry(call, side, units, cap_, price);
        else machine_.order(call, side, units, price);
    }

    bool passed(double) override { return false; }

    void calculate(double, bool) override {
        for (const auto& token : words(calls_[bar_])) send(token);
    }

    void filled(const Fill& fill) override {
        if (fill.refused) return;
        const auto& call = sent_.at(fill.call.ref);
        const auto sign = fill.side == Side::Buy ? "+" : "-";
        char tick[64];
        const auto end = std::to_chars(tick, tick + sizeof tick, fill.price, std::chars_format::fixed);
        if (end.ec != std::errc{}) invalid("tick", std::to_string(fill.price));
        fills_.push_back(std::to_string(bar_) + ":" + call.name + ":" + sign + amount(fill.steps)
                         + "@" + std::string(tick, end.ptr) + ":" + call.kinds.at(fill.leg));
    }

public:
    explicit Player(const Program& p)
        : cap_(number<std::size_t>(p.cap)), any_(p.rule == "ANY"), calls_(split(p.calls, '|')) {
        if (!any_ && p.rule != "FIFO") invalid("FIFO or ANY", p.rule);
        if (calls_.size() != 10) invalid("ten call lists", p.calls);
        for (auto& list : calls_) {
            if (!list.empty() && list.front() == ' ') list.erase(0, 1);
            if (!list.empty() && list.back() == ' ') list.pop_back();
        }

        // Leave just the order in which these ids first had lots.
        for (auto id : words(p.before)) {
            if (id.empty()) invalid("lot id", p.before);
            // The underscore in strategy.close_0 is part of the id.
            const auto suffix = id.find("strategy.close_");
            std::replace(id.begin(), id.begin() + std::min(suffix, id.size()), '_', ' ');
            for (auto side : {Side::Buy, Side::Sell}) {
                machine_.start();
                machine_.order({id, id, 2, 0}, side, step);
                machine_.jump(1);
            }
        }
    }

    Result play(const std::string& bars) {
        const auto path = words(bars);
        if (path.size() != calls_.size()) invalid("ten bars", bars);
        Run run(machine_, When{}, *this);
        for (; bar_ < path.size(); ++bar_) {
            const auto b = split(path[bar_], ',');
            if (b.size() != 4) invalid("open,high,low,close", path[bar_]);
            const double open = number<Steps>(b[0]), high = number<Steps>(b[1]);
            const double low = number<Steps>(b[2]), close = number<Steps>(b[3]);
            const bool low_first = open - low <= high - open;
            run.open(open);
            run.move(low_first ? low : high);
            run.move(low_first ? high : low);
            run.close(close);
        }
        return {join(fills_), amount(machine_.held())};
    }
};

struct Counts {
    std::size_t equal = 0, different = 0, either = 0, either_equal = 0, errors = 0;
    Words details;
    std::map<std::string, std::size_t> reasons;

    void unreadable(const std::string& label, const std::exception& error) {
        ++errors;
        std::cout << "NOT COMPARED " << label << ": " << error.what() << '\n';
    }

    void compare(const Program& p, const std::string& label, const std::string& position = "",
                 bool ambiguous = false, const std::string& decides = "-") {
        const auto result = Player(p).play(p.bars);
        const bool same = p.fills == result.fills && (position.empty() || position == result.position);
        if (ambiguous) {
            ++either;
            if (same) ++either_equal;
            return;
        }
        if (same) {
            ++equal;
            return;
        }
        ++different;
        if (details.size() < 25) {
            std::string detail = "FAIL " + label + "\n  expected " + p.fills;
            if (!position.empty()) detail += " | position " + position;
            detail += "\n  got " + result.fills;
            if (!position.empty()) detail += " | position " + result.position;
            details.push_back(detail + "\n  decides " + decides);
        }
        if (decides != "-")
            for (const auto& name : split(decides, ',')) ++reasons[name];
    }

    bool print(const std::string& path) const {
        std::cout << path << ": programs " << equal + different + either
                  << ", equal " << equal << ", different " << different
                  << ", either order " << either << " (" << either_equal << " of them equal)\n";
        for (const auto& detail : details) std::cout << detail << '\n';
        std::vector<std::pair<std::string, std::size_t>> sorted(reasons.begin(), reasons.end());
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
        for (const auto& item : sorted)
            std::cout << "  decides " << item.first << ": " << item.second << '\n';
        return !different && !errors;
    }
};

bool read_line(std::istream& input, std::string& line) {
    if (!std::getline(input, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

bool table(const std::string& path) {
    const std::string header =
        "set\ttest\tn\tcap\tclose rule\tids before\tcalls\tbars\tfills\tposition at the end\tnote\tdecides";
    std::ifstream input(path);
    std::string line;
    if (!read_line(input, line) || line != header) {
        std::cout << "NOT COMPARED " << path << ":1: expected header '" << header
                  << "', got '" << line << "'\n";
        return false;
    }
    Counts counts;
    std::size_t lines = 1;
    while (read_line(input, line)) {
        ++lines;
        try {
            const auto row = split(line, '\t');
            if (row.size() != 12 || std::find(row.begin(), row.end(), "") != row.end())
                invalid("12 nonempty fields", line);
            if (row[1] != "fit" && row[1] != "blind") invalid("fit or blind", row[1]);
            number<std::size_t>(row[2]);
            if (row[10] != "-" && row[10] != "either order") invalid("note", row[10]);
            counts.compare({row[3], row[4], row[5], row[6], row[7], row[8]},
                           row[0] + " n=" + row[2], row[9], row[10] == "either order", row[11]);
        } catch (const std::exception& error) {
            counts.unreadable(path + ":" + std::to_string(lines), error);
        }
    }
    if (input.bad() || !input.eof() || lines == 1) {
        std::cout << "NOT COMPARED " << path << ": expected complete nonempty table, got "
                  << lines - 1 << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    return counts.print(path);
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
        return counts.print("bars") ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        if (!table(argv[i])) good = false;
    return good ? 0 : 1;
}
