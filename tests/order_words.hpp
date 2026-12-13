#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace order_words {
using pineforge::QuantityIntent;
using pineforge::order_machine::Machine;
using pineforge::order_machine::Price;
using pineforge::order_machine::Side;
using pineforge::order_machine::Steps;
using Words = std::vector<std::string>;

// The first program starts at a numbered close, buys at the next open
// and closes immediately on the second calculation. The second program
// touches a limit without going far enough through it.
inline constexpr char money_example[] =
    "set\ttest\tn\taccount\tcap\torders on close\tids before\tlots before\tbars\tcalls\t"
    "fills\tposition at each close\tmargin calls\ttouches\tdecides\tfirst extreme\traw bars\t"
    "equity at each close\tclose rule\tcalc after fills\tfill limits beyond\tcalculations\n"
    "walk\trecorded\t701\tcapital=8500;long=1;short=1;slippage=0;fee=unit 0;step=1;tick=1;point=1"
    "\t5\tno\t-\t-\t43,43,43,43 43,49,41,47 47,47,47,47 47,47,47,47 47,47,47,47 "
    "47,47,47,47 47,47,47,47 47,47,47,47 47,47,47,47 47,47,47,47 ?"
    "\t0.2 buy=entry:lot:buy:7:mkt | 1.2 sell=close:lot:all:line1!"
    "\t1:buy:+7@43:mkt 1:sell:-7@47:mkt\t0,7,0,0,0,0,0,0,0,0\t0\t-\t-\tLLLLLLLLL\t-"
    "\t8500,8528,8528,8528,8528,8528,8528,8528,8528,8528\tANY\tyes\t0"
    "\t0.2:0:8500.00 1.1:7:8500.00 1.2:7:8528.00 2.1:0:8528.00 3.1:0:8528.00 "
    "4.1:0:8528.00 5.1:0:8528.00 6.1:0:8528.00 7.1:0:8528.00 8.1:0:8528.00 9.1:0:8528.00\n"
    "walk\trecorded\t703\tcapital=7450;long=1;short=1;slippage=0;fee=unit 0;step=1;tick=1;point=1"
    "\t5\tyes\t-\t-\t43,43,43,43 43,51,37,43 43,43,43,43 43,43,43,43 43,43,43,43 "
    "43,43,43,43 43,43,43,43 43,43,43,43 43,43,43,43 43,43,43,43 43"
    "\t0.1 bid=order:bid:buy:7:lim38:cancel=pair offer=entry:ask:sell:7:lim57:cancel=pair "
    "guard=exit:guard:bid:all:sell:start57+start_ticks15+offset6:reduce=rest "
    "target=exit:target:ask:all:buy:profit13+loss16 | 1.1 cancel_all"
    "\t-\t0,0,0,0,0,0,0,0,0,0\t0\t-\t-\tLLLLLLLLL\t-"
    "\t7450,7450,7450,7450,7450,7450,7450,7450,7450,7450\tFIFO\tno\t3"
    "\t0.1:0:7450.00 1.1:0:7450.00 2.1:0:7450.00 3.1:0:7450.00 4.1:0:7450.00 "
    "5.1:0:7450.00 6.1:0:7450.00 7.1:0:7450.00 8.1:0:7450.00 9.1:0:7450.00\n";

// The last order closes the trade at the next open, after the recorded
// fills. It also earns a calculation outside the recorded window.
inline constexpr char money_trade_example[] =
    "set\ttest\tn\taccount\tcap\torders on close\tids before\tlots before\tbars\tcalls\t"
    "fills\tposition at each close\tmargin calls\ttouches\tdecides\tfirst extreme\traw bars\t"
    "equity at each close\tclose rule\tcalc after fills\tfill limits beyond\tcalculations\ttrades\n"
    "walk\trecorded\t709\tcapital=7377;long=1;short=1;slippage=0;fee=unit 0;step=1;tick=1;point=1"
    "\t5\tno\t-\t-\t61,61,61,61 67,69,66,67 67,67,67,67 67,67,67,67 67,67,67,67 "
    "67,67,67,67 67,67,67,67 67,67,67,67 67,67,67,67 67,67,67,67 73"
    "\t0.1 buy=entry:lot:buy:5:lim68+stp63 | 9.1 settle=close_all"
    "\t1:buy:+5@67:sl\t0,5,5,5,5,5,5,5,5,5\t0\t-\t-\tLLLLLLLLL\t-"
    "\t7377,7377,7377,7377,7377,7377,7377,7377,7377,7377\tFIFO\tyes\t0"
    "\t0.1:0:7377.00 1.1:5:7377.00 1.2:5:7377.00 2.1:5:7377.00 3.1:5:7377.00 "
    "4.1:5:7377.00 5.1:5:7377.00 6.1:5:7377.00 7.1:5:7377.00 8.1:5:7377.00 9.1:5:7377.00"
    "\t5@67>73:?/?\n";

// The direct reader decodes some fields during replay. The machine can
// also throw invalid_argument, so only mark errors in recorded fields.
struct InvalidRecording : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

[[noreturn]] inline void invalid(const std::string& field, const std::string& value) {
    throw InvalidRecording("expected " + field + ", got '" + value + "'");
}

struct TableCounts {
    std::size_t read = 0, equal = 0, different = 0;
    std::map<std::string, std::size_t> reasons;

    void not_compared(const std::string& where, std::string reason) {
        std::cout << "NOT COMPARED " << where << ": " << reason << '\n';
        // Keep the offending value on the row, not in the grouping key.
        const auto got = reason.find(", got '");
        if (got != std::string::npos) reason.resize(got);
        std::replace(reason.begin(), reason.end(), '\n', ' ');
        ++reasons[reason];
    }

    void summary(const std::string& path) const {
        std::cout << "table " << path << ": " << read << " programs, " << equal << " equal, "
                  << different << " different, " << read - equal - different << " not compared (";
        if (reasons.empty()) std::cout << "none";
        const char* separator = "";
        for (const auto& reason : reasons) {
            std::cout << separator << reason.first << ": " << reason.second;
            separator = "; ";
        }
        std::cout << ")\n";
    }
};

inline Words split(const std::string& text, char delimiter) {
    Words result;
    std::size_t begin = 0;
    for (;;) {
        const auto end = text.find(delimiter, begin);
        result.push_back(text.substr(begin, end - begin));
        if (end == std::string::npos) return result;
        begin = end + 1;
    }
}

inline constexpr char money_header[] =
    "set\ttest\tn\taccount\tcap\torders on close\tids before\tlots before\tbars\tcalls\t"
    "fills\tposition at each close\tmargin calls\ttouches\tdecides\tfirst extreme\traw bars\t"
    "equity at each close";
inline constexpr char money_columns[] =
    "\tclose rule\tcalc after fills\tfill limits beyond\tcalculations";

inline Words words(const std::string& text) {
    return text == "-" ? Words{} : split(text, ' ');
}

inline std::string join(const Words& parts, const std::string& separator = " ") {
    if (parts.empty()) return "-";
    std::string result = parts.front();
    for (std::size_t i = 1; i < parts.size(); ++i) result += separator + parts[i];
    return result;
}

// Check the reader's public verdict and totals together. Keep the expected
// failure reports out of the run's output unless a check itself fails.
template<class Replay>
bool check_money_outcomes(Replay replay, bool expect_extra_fill_success = false) {
    std::istringstream sample(money_trade_example);
    std::string header, line;
    std::getline(sample, header);
    std::getline(sample, line);
    const auto original = split(line, '\t');
    const auto check = [&](const Words& row, const std::string& name, bool success,
                           const std::string& totals, const std::string& detail) {
        std::istringstream input(header + "\n" + join(row, "\t") + "\n");
        std::ostringstream output;
        const auto passed = [&] {
            struct Restore {
                std::streambuf* saved;
                ~Restore() { std::cout.rdbuf(saved); }
            } restore{std::cout.rdbuf(output.rdbuf())};
            return replay(input, name);
        }();
        const auto summary = "table " + name + ": 1 programs, 0 equal, " + totals;
        const auto report = output.str();
        if (passed == success && report.find(summary) != std::string::npos &&
            report.find(detail) != std::string::npos) return true;
        std::cout << "FAIL " << name << ": expected success=" << success << ", " << summary << " and " << detail
                  << "; got success=" << passed << "\n" << report;
        return false;
    };

    // The capital parses as a finite double. It is the balance produced
    // at the first calculation that cannot be printed as a fixed decimal.
    auto large = original;
    large.at(3).replace(0, large.at(3).find(';'), "capital=1e100");
    const bool balance = check(large, "played balance", false, "1 different, 0 not compared", "decimal");

    auto missing = original;
    missing.at(10) = "-";
    const bool extra = check(missing, "extra fill", expect_extra_fill_success,
                             "1 different, 0 not compared", original.at(10));

    auto outside = original;
    const auto bars = split(outside.at(11), ',').size();
    outside.at(10).replace(0, outside.at(10).find(':'), std::to_string(bars));
    const bool window = check(outside, "recorded fill outside window", false,
                              "0 different, 1 not compared", "NOT COMPARED recorded fill outside window:2");
    return balance && extra && window;
}

template<class T>
bool parse_number(const std::string& text, T& value) {
    const auto end = text.data() + text.size();
    const auto read = std::from_chars(text.data(), end, value);
    return read.ec == std::errc{} && read.ptr == end && value >= 0 && std::isfinite(value);
}

template<class T>
T number(const std::string& text) {
    T value{};
    if (!parse_number(text, value)) invalid("nonnegative number", text);
    return value;
}

inline bool same_units(double recorded, const std::string& played) {
    double units{};
    return parse_number(played, units) && recorded == units;
}

inline double signed_value(const std::string& text) {
    if (text.empty() || (text.front() != '+' && text.front() != '-')) return number<double>(text);
    return (text.front() == '-' ? -1 : 1) * number<double>(text.substr(1));
}

using Moment = std::pair<std::size_t, std::size_t>;

inline Moment moment(const std::string& text, std::size_t bars) {
    const auto parts = split(text, '.');
    if (parts.size() != 2) invalid("bar.calculation", text);
    Moment at{number<std::size_t>(parts[0]), number<std::size_t>(parts[1])};
    if (at.first >= bars || !at.second) invalid("bar.calculation", text);
    return at;
}

inline std::string stamp(Moment at) {
    return std::to_string(at.first) + "." + std::to_string(at.second);
}

template<class Send>
void read_calls(const std::string& text, std::size_t bars, const Words& calculations, Send send) {
    if (text == "-") return;
    for (const auto& list : split(text, '|')) {
        std::istringstream input(list);
        std::string token;
        if (!(input >> token)) invalid("bar.calculation", list);
        const auto at = moment(token, bars);
        const auto prefix = stamp(at) + ":";
        if (!calculations.empty() &&
            std::none_of(calculations.begin(), calculations.end(), [&](const std::string& reading) {
                return reading.compare(0, prefix.size(), prefix) == 0;
            }))
            invalid("a recorded calculation for the calls", token);
        if (!(input >> token)) invalid("calculation and calls", list);
        do {
            // A group adds a second '=' to a named call.
            const auto end = token.find('=');
            if (end == std::string::npos) {
                if (token != "cancel_all" && token.find("cancel:") != 0 &&
                    token.find("cancel_close:") != 0) invalid("name=call or cancellation", token);
                send(at, "-", token);
            } else {
                if (!end || end + 1 == token.size()) invalid("name=call", token);
                send(at, token.substr(0, end), token.substr(end + 1));
            }
        } while (input >> token);
    }
}

inline bool take_immediate(std::string& word) {
    if (word.empty() || word.back() != '!') return false;
    word.pop_back();
    if (word != "close_all" && word.find("close:") != 0) invalid("! only on a close", word);
    return true;
}

template<class Call>
void read_size(Call& call, const std::string& size) {
    if (size == "half") call.percent = 50;
    else if (size == "quarter") call.percent = 25;
    else if (size != "all") call.qty = number<double>(size);
}

inline pineforge::order_machine::Group group_of(const std::string& word, bool exit) {
    using pineforge::order_machine::Group;
    const auto pair = split(word, '=');
    if (pair.size() != 2 || pair[1].empty()) invalid("group", word);
    if (pair[0] == "reduce") return {Group::Reduce, pair[1]};
    if (!exit && pair[0] == "cancel") return {Group::Cancel, pair[1]};
    invalid(exit ? "reduce group" : "cancel or reduce group", word);
}

// The strategy takes levels in price units and distances in ticks.
// The machine takes both in price units. Keep the two starts separate
// until the machine resolves them against the lot's opening price.
struct Levels {
    static constexpr double absent = std::numeric_limits<double>::quiet_NaN();
    double limit = absent, stop = absent, trail_price = absent;
    double profit = absent, loss = absent, trail_points = absent, offset = absent;

    Levels(const std::string& spec, double tick, bool exit) {
        for (const auto& term : split(spec, '+')) {
            const auto end = term.find_first_of("0123456789");
            const auto key = term.substr(0, end);
            if (end == std::string::npos) invalid("price or distance", term);
            const auto count = number<Steps>(term.substr(end));
            const auto set = [&](double& field, double value) {
                if (!std::isnan(field)) invalid("one value per price or distance", spec);
                field = value;
            };
            if (key == "lim") set(limit, count * tick);
            else if (key == "stp") set(stop, count * tick);
            else if (exit && key == "start") set(trail_price, count * tick);
            else if (exit && key == "start_ticks") set(trail_points, count);
            else if (exit && key == "offset") set(offset, count);
            else if (exit && key == "profit") set(profit, count);
            else if (exit && key == "loss") set(loss, count);
            else invalid("known price or distance", term);
        }
        if ((std::isfinite(trail_price) || std::isfinite(trail_points)) != std::isfinite(offset))
            invalid("trail start and offset", spec);
    }
};

// The extended table prints equity to cents. Compare the printed value
// exactly, without a band around it.
inline std::string decimal(double value, int places = -1) {
    char digits[64];
    const auto end = places < 0
        ? std::to_chars(digits, digits + sizeof digits, value, std::chars_format::fixed)
        : std::to_chars(digits, digits + sizeof digits, value, std::chars_format::fixed, places);
    if (end.ec != std::errc{})
        throw std::range_error("expected decimal, got '" + std::to_string(value) + "'");
    std::string result(digits, end.ptr);
    if (places > 0) {
        while (result.back() == '0') result.pop_back();
        if (result.back() == '.') result.pop_back();
    }
    return result == "-0" ? "0" : result;
}

struct MoneyReadings {
    Words calculations, equity;

    void record(Moment at, const std::string& position, double balance, bool closing) {
        const auto money = decimal(balance, 2);
        calculations.push_back(stamp(at) + ":" + position + ":" + money);
        if (closing) equity.push_back(money);
    }
};

struct MoneySettings {
    bool any = false, after_fills = false;
    int through = 0;
    MoneyReadings expected;

    // The window begins at a close. Earlier calculations of that first
    // bar are outside it; every following bar starts at calculation one.
    std::size_t first = 1;

    bool has_readings() const { return !expected.calculations.empty(); }

    void read(const Words& row, std::size_t bars) {
        if (row[18] != "FIFO" && row[18] != "ANY") invalid("FIFO or ANY", row[18]);
        if (row[19] != "yes" && row[19] != "no") invalid("calc after fills yes or no", row[19]);
        any = row[18] == "ANY";
        after_fills = row[19] == "yes";
        through = number<int>(row[20]);
        for (const auto& reading : words(row[21])) {
            const auto parts = split(reading, ':');
            if (parts.size() != 3) invalid("bar.calculation:position:equity", reading);
            const auto at = moment(parts[0], bars);
            if (!has_readings()) {
                if (at.first != 0) invalid("first closing calculation", reading);
                first = at.second;
            }
            expected.calculations.push_back(stamp(at) + ":" + decimal(signed_value(parts[1]))
                                            + ":" + decimal(signed_value(parts[2])));
        }
        if (!has_readings()) invalid("calculation readings", row[21]);
        if (row[17] != "-") {
            const auto values = split(row[17], ',');
            if (values.size() != bars) invalid("equity at each close", row[17]);
            for (const auto& value : values) expected.equity.push_back(decimal(signed_value(value)));
        }
    }
};

inline Side side_of(const std::string& word) {
    if (word == "buy") return Side::Buy;
    if (word == "sell") return Side::Sell;
    invalid("buy or sell", word);
}

inline QuantityIntent wish(const std::string& text, double step) {
    if (text == "all") return QuantityIntent::all();
    if (text == "half") return QuantityIntent::fraction(1, 2);
    if (text == "quarter") return QuantityIntent::fraction(1, 4);
    const auto units = number<double>(text);
    return units > 0 && pineforge::order_action::asked_step_count(units, step) == 0
        ? QuantityIntent::all() : QuantityIntent::units(units);
}

inline std::string close_key(std::size_t index) {
    return "Close entry(s) order strategy.close_" + std::to_string(index);
}

inline std::size_t close_index(const std::string& line) {
    if (line.compare(0, 4, "line") != 0) invalid("close line", line);
    const auto n = number<int>(line.substr(4));
    if (!n) invalid("line starting at one", line);
    return n - 1;
}

inline std::string close_key(const std::string& line) {
    if (line == "all") return "Close position order";
    return close_key(close_index(line));
}

inline std::string kind(Price::Kind price) {
    if (price == Price::Market) return "mkt";
    if (price == Price::Limit) return "lim";
    if (price == Price::StopLimit) return "sl";
    return "stp"; // includes a trail
}

inline std::string amount(Steps steps, std::size_t places) {
    auto digits = std::to_string(steps);
    const auto start = steps < 0 ? 1U : 0U;
    while (digits.size() < start + places + 1) digits.insert(start, 1, '0');
    digits.insert(digits.size() - places, 1, '.');
    while (digits.back() == '0') digits.pop_back();
    if (digits.back() == '.') digits.pop_back();
    return digits;
}

// Decode the recorded step before playing. Only the number of whole
// steps comes from the engine when a fill or trade is reported.
struct UnitScale {
    Steps digits;
    std::size_t places;

    explicit UnitScale(double step) {
        auto text = decimal(step);
        const auto dot = text.find('.');
        places = dot == std::string::npos ? 0 : text.size() - dot - 1;
        if (places) text.erase(dot, 1);
        digits = number<Steps>(text);
    }

    std::string units(Steps count) const { return amount(count * digits, places); }
};

// Leave just the order in which these ids first had lots.
inline void remember(Machine& machine, const std::string& id, double step) {
    for (auto side : {Side::Buy, Side::Sell}) {
        machine.start();
        machine.order({id, id, 2, 0}, side, step);
        machine.jump(1);
    }
}

// In one slot the youngest id comes first, but lots of one id keep their order.
inline std::size_t lot_rank(const std::string& id, std::size_t count, std::size_t younger) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    const auto slot = (hash ^ (hash >> 16)) & (count <= 12 ? 15U : 31U);
    return slot * count + younger;
}

} // namespace order_words
