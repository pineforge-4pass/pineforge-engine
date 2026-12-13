#include "order_words.hpp"

#include <pineforge/order_run.hpp>

#include <algorithm>
#include <charconv>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace order_words;
using namespace pineforge::order_machine;

struct Program {
    std::string cap, on_close, before, bars, calls, fills, calculations, positions;
};

const Program programs[] = {
// Recorded on TradingView in December 2026. All prices of a program have been moved by one constant.
#include "order_calculation_programs.inc"
};

constexpr double step = 0.001;

std::string lot_id(const std::string& id) {
    if (id.empty()) invalid("lot id", id);
    if (id == "close_all") return close_key("all");
    if (id.compare(0, 6, "close_") == 0) return close_key(number<std::size_t>(id.substr(6)));
    return id;
}

Leg price(const std::string& word, std::size_t text) {
    const auto name = word.substr(0, 3);
    if (name != "lim" && name != "stp") invalid("limit or stop", word);
    const double level = number<Steps>(word.substr(3));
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
};

class Player : public Host {
    using Action = std::function<void(Machine&)>;
    struct Sent {
        std::string name;
        Words kinds;
    };

    Machine machine_{{step, 1}, lot_rank};
    std::map<std::string, std::vector<Action>> calls_;
    std::vector<Sent> sent_;
    std::size_t bar_ = 0, calculation_ = 0;
    Trades trades_;
    Words fills_, calculations_, positions_;

    Action read_call(const std::string& token, std::size_t cap) {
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
            const auto size = all ? QuantityIntent::all() : wish(w[2], step);
            const auto from = immediate ? From::ThisPoint : From::NextPoint;
            const Call call{key, key, 3, ref, from, {}, text};
            kinds.push_back(kind(Price::Market));
            return [=](Machine& m) { m.close(call, scope, size); };
        }
        if (immediate) invalid("! only on a close", token);
        if (w[0] == "exit" && w.size() == 6) {
            const Call call{w[1], w[1], 4, ref, From::NextPoint, {}, text};
            const Scope scope{w[2] == "*" ? "" : w[2]};
            const auto size = wish(w[3], step);
            side_of(w[4]); // The held lot determines the side of its exit.
            std::vector<Leg> legs;
            for (const auto& term : split(w[5], '+')) {
                const auto leg = price(term, text);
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
        const auto leg = w[4] == "mkt" ? Leg{Price::Market} : price(w[4], text);
        const Price at{leg.kind, leg.level};
        kinds.push_back(kind(at.kind));
        if (entry) return [=](Machine& m) { m.entry(call, side, units, cap, at); };
        return [=](Machine& m) { m.order(call, side, units, at); };
    }

    bool passed(double) override { return false; }

    void calculate(double, bool closing) override {
        const auto at = std::to_string(bar_) + "." + std::to_string(++calculation_);
        const auto position = amount(machine_.held(), 3);
        if (bar_ >= 4 && bar_ <= 7)
            calculations_.push_back(at + ":" + position + "/" + std::to_string(trades_.open.size())
                                    + "/" + std::to_string(trades_.closed));
        if (closing) positions_.push_back(position);
        const auto list = calls_.find(at);
        if (list != calls_.end())
            for (const auto& send : list->second) send(machine_);
    }

    void filled(const Fill& fill) override {
        if (fill.refused) return;
        trades_.record(fill);
        const auto& call = sent_.at(fill.call.ref);
        const auto sign = fill.side == Side::Buy ? "+" : "-";
        char tick[64];
        const auto end = std::to_chars(tick, tick + sizeof tick, fill.price, std::chars_format::fixed);
        if (end.ec != std::errc{}) invalid("tick", std::to_string(fill.price));
        fills_.push_back(std::to_string(bar_) + ":" + call.name + ":" + sign + amount(fill.steps, 3)
                         + "@" + std::string(tick, end.ptr) + ":" + call.kinds.at(fill.leg));
    }

public:
    Result play(const Program& p, const Words& bars) {
        if (p.on_close != "yes" && p.on_close != "no") invalid("yes or no", p.on_close);
        const auto cap = number<std::size_t>(p.cap);
        if (p.before != "-")
            for (const auto& id : split(p.before, ',')) remember(machine_, lot_id(id), step);

        // Read even calls whose calculation might not happen on this run.
        if (p.calls != "-") {
            for (auto list : split(p.calls, '|')) {
                if (!list.empty() && list.front() == ' ') list.erase(0, 1);
                if (!list.empty() && list.back() == ' ') list.pop_back();
                const auto tokens = words(list);
                if (tokens.size() < 2) invalid("calculation and calls", list);
                const auto& at = tokens.front();
                if (at.size() != 3 || at[0] < '0' || at[0] > '8' || at[1] != '.'
                    || at[2] < '1' || at[2] > '4') invalid("bar.calculation", at);
                auto& actions = calls_[at];
                for (std::size_t i = 1; i < tokens.size(); ++i)
                    actions.push_back(read_call(tokens[i], cap));
            }
        }

        Run run(machine_, When{true, false, p.on_close == "yes"}, *this);
        for (; bar_ < 9; ++bar_) {
            const auto b = split(bars[bar_], ',');
            if (b.size() != 4) invalid("open,high,low,close", bars[bar_]);
            const double open = number<Steps>(b[0]), high = number<Steps>(b[1]);
            const double low = number<Steps>(b[2]), close = number<Steps>(b[3]);
            const bool low_first = open - low <= high - open;
            calculation_ = 0;
            run.open(open);
            run.move(low_first ? low : high);
            run.move(low_first ? high : low);
            run.close(close);
        }
        calculation_ = 0;
        if (bars.size() == 10) run.open(number<Steps>(bars.back()));
        return {join(fills_), join(calculations_), join(positions_, ",")};
    }
};

void read_position(const std::string& value) {
    number<double>(!value.empty() && value.front() == '-' ? value.substr(1) : value);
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
        if (bar > 9 || trade.size() != 2 || trade[0].find_first_of("+-") != 0)
            invalid("signed units at a tick", fill);
        number<double>(trade[0].substr(1));
        if (bar == 9 && !has_open) continue;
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
        read_position(counts[0]);
        number<std::size_t>(counts[1]);
        number<std::size_t>(counts[2]);
    }
    const auto positions = split(p.positions, ',');
    if (positions.size() != 9) invalid("nine positions", p.positions);
    for (const auto& value : positions) read_position(value);
    return {join(fills), p.calculations, p.positions};
}

struct Counts {
    std::size_t programs = 0, equal = 0, fills = 0, calculations = 0, positions = 0;
    Words details;
    bool errors = false;

    void unreadable(const std::string& label, const std::exception& error) {
        errors = true;
        std::cout << "NOT COMPARED " << label << ": " << error.what() << '\n';
    }

    void compare(const Program& p, const std::string& label) {
        const auto bars = words(p.bars);
        if (bars.size() != 9 && bars.size() != 10) invalid("nine bars and optional open", p.bars);
        const auto want = expected(p, bars.size() == 10);
        const auto got = Player().play(p, bars);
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
        check("calculations", want.calculations, got.calculations, calculations);
        check("positions", want.positions, got.positions, positions);
        if (differences.empty()) ++equal;
        else if (details.size() < 25)
            details.push_back("FAIL " + label + ": " + join(differences, ", ") + first);
    }

    bool print(const std::string& path) const {
        std::cout << path << ": programs " << programs << ", equal " << equal
                  << ", fills differ " << fills << ", calculations differ " << calculations
                  << ", positions differ " << positions << '\n';
        for (const auto& detail : details) std::cout << detail << '\n';
        return !errors && programs == equal;
    }
};

bool table(const std::string& path) {
    const std::string header = "set\ttest\tn\tcap\torders on close\tids before\tbars\tcalls\tfills"
                               "\tcalculations\tposition at each close";
    std::ifstream input(path);
    std::string line;
    const auto read_line = [&] {
        if (!std::getline(input, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    if (!read_line() || line != header) {
        std::cout << "NOT COMPARED " << path << ":1: expected header '" << header
                  << "', got '" << line << "'\n";
        return false;
    }
    Counts counts;
    std::size_t lines = 1;
    while (read_line()) {
        ++lines;
        try {
            const auto row = split(line, '\t');
            if (row.size() != 11 || std::find(row.begin(), row.end(), "") != row.end())
                invalid("11 nonempty fields", line);
            if (row[1] != "fit" && row[1] != "blind") invalid("fit or blind", row[1]);
            number<std::size_t>(row[2]);
            counts.compare({row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10]},
                           row[0] + " n=" + row[2]);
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
        return counts.print("calculations") ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i)
        if (!table(argv[i])) good = false;
    return good ? 0 : 1;
}
