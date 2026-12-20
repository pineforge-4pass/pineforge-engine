#pragma once

#include "trade_print.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/bar.hpp>
#include <orders/call.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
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
using Machine = pine::orders::Desk;
using pineforge::order_machine::Price;
using pineforge::order_machine::Side;
using pineforge::order_machine::Steps;
using Words = std::vector<std::string>;

// Run the table reader itself. Two seed orders leave a spare slot before
// the resting bar. Their fills and both sales must use the chart opens.
template<class Replay>
bool check_program_bars(const std::string& player, Replay replay) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = player + "-program-" + std::to_string(stamp) + ".tsv";
    const auto output = path + ".jsonl";
    std::ofstream table(path), bars(path + ".bars.tsv");
    table << "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
             "book after each call\torders at the end\ttrades\tclose rule\n";
    for (const auto* set : {"sun", "rain"})
        table << set << "\tfit\t8\t3\topen\tA+1 B+2\t-\torder:X:sell:1 order:Y:sell:2\t"
                        "B+2 0\t1:sell:1:mkt 2:sell:2:mkt\tS1>1:1 S2>2:2\tFIFO\n";
    bars << "set\tn\tk\ttime\topen\thigh\tlow\tclose\n"
            "sun\t8\t0\t90000000\t41\t46\t40\t43\n"
            "sun\t8\t1\t90900000\t47\t50\t46\t49\n"
            "sun\t8\t2\t91800000\t53\t59\t51\t57\n"
            "sun\t8\t3\t92700000\t61\t65\t60\t62\n"
            "sun\t8\t4\t93600000\t67\t71\t66\t69\n"
            "sun\t8\t5\t94500000\t73\t76\t72\t74\n"
            "sun\t8\t6\t95400000\t79\t83\t78\t81\n";
    table.close();
    bars.close();
    if (!table || !bars || !replay(path, output.c_str())) {
        std::cout << "NOT COMPARED " << player << ": expected a complete fixture replay, got a failure\n";
        return false;
    }

    std::ifstream printed(output);
    std::string row, fallback, extra;
    if (!std::getline(printed, row) || !std::getline(printed, fallback) ||
        std::getline(printed, extra) || !printed.eof() || printed.bad()) {
        std::cout << "NOT COMPARED " << player << ": expected two prints, got "
                  << row << '\n' << fallback << '\n' << extra << '\n';
        return false;
    }
    const auto begin = row.find("\"played\":{\"trades\":[");
    const auto end = row.find("],\"end_position\":", begin);
    const auto trades = end == std::string::npos ? "" : row.substr(begin, end - begin);
    if (trades.find("\"entry\":\"S1\",\"exit\":\"1\",\"entry_price\":47,\"exit_price\":73,") == std::string::npos ||
        trades.find("\"entry\":\"S2\",\"exit\":\"2\",\"entry_price\":53,\"exit_price\":73,") == std::string::npos ||
        std::count(trades.begin(), trades.end(), '}') != 2) {
        std::cout << "FAIL " << player << ": expected S1 at 47 and S2 at 53 to sell at 73, got "
                  << row << '\n';
        return false;
    }
    if (row.find("\"bars\":\"recorded\"") == std::string::npos ||
        fallback.find("\"bars\":\"set-up\"") == std::string::npos) {
        std::cout << "FAIL " << player << ": expected recorded then set-up bars, got "
                  << row << '\n' << fallback << '\n';
        return false;
    }
    return true;
}

// The first program starts at a numbered close, buys at the next open
// and closes immediately on the second calculation. The second program
// touches a limit without going far enough through it.
inline constexpr char money_example[] =
    "set\ttest\tn\taccount\tcap\torders on close\tids before\tlots before\tbars\tcalls\t"
    "fills\tposition at each close\tmargin calls\ttouches\tdecides\tfirst extreme\traw bars\t"
    "equity at each close\tclose rule\tcalc after fills\tfill limits beyond\tcalculations\n"
    "mock\tfit\t21\tcapital=6240;long=1;short=1;slippage=0;fee=unit 0;step=1;tick=1;point=1"
    "\t5\tno\t-\t-\t112,112,112,112 112,120,109,117 117,117,117,117 117,117,117,117 117,117,117,117 "
    "117,117,117,117 117,117,117,117 117,117,117,117 117,117,117,117 117,117,117,117 ?"
    "\t0.2 buy=entry:lot:buy:4:mkt | 1.2 sell=close:lot:all:line1!"
    "\t1:buy:+4@112:mkt 1:sell:-4@117:mkt\t0,4,0,0,0,0,0,0,0,0\t0\t-\t-\tLLLLLLLLL\t-"
    "\t6240,6260,6260,6260,6260,6260,6260,6260,6260,6260\tANY\tyes\t0"
    "\t0.2:0:6240.00 1.1:4:6240.00 1.2:4:6260.00 2.1:0:6260.00 3.1:0:6260.00 "
    "4.1:0:6260.00 5.1:0:6260.00 6.1:0:6260.00 7.1:0:6260.00 8.1:0:6260.00 9.1:0:6260.00\n"
    "mock\tfit\t23\tcapital=5310;long=1;short=1;slippage=0;fee=unit 0;step=1;tick=1;point=1"
    "\t5\tyes\t-\t-\t96,96,96,96 96,104,91,96 96,96,96,96 96,96,96,96 96,96,96,96 "
    "96,96,96,96 96,96,96,96 96,96,96,96 96,96,96,96 96,96,96,96 96"
    "\t0.1 bid=order:bid:buy:2:lim92:cancel=pair offer=entry:ask:sell:2:lim109:cancel=pair "
    "guard=exit:guard:bid:all:sell:start109+start_ticks12+offset4:reduce=rest "
    "target=exit:target:ask:all:buy:profit11+loss14 | 1.1 cancel_all"
    "\t-\t0,0,0,0,0,0,0,0,0,0\t0\t-\t-\tLLLLLLLLL\t-"
    "\t5310,5310,5310,5310,5310,5310,5310,5310,5310,5310\tFIFO\tno\t3"
    "\t0.1:0:5310.00 1.1:0:5310.00 2.1:0:5310.00 3.1:0:5310.00 4.1:0:5310.00 "
    "5.1:0:5310.00 6.1:0:5310.00 7.1:0:5310.00 8.1:0:5310.00 9.1:0:5310.00\n";

// The last order closes the trade at the next open, after the listed
// fills. It also earns a calculation outside the listed window.
inline constexpr char money_trade_example[] =
    "set\ttest\tn\taccount\tcap\torders on close\tids before\tlots before\tbars\tcalls\t"
    "fills\tposition at each close\tmargin calls\ttouches\tdecides\tfirst extreme\traw bars\t"
    "equity at each close\tclose rule\tcalc after fills\tfill limits beyond\tcalculations\ttrades\n"
    "mock\tfit\t29\tcapital=6115;long=1;short=1;slippage=0;fee=unit 0;step=1;tick=1;point=1"
    "\t5\tno\t-\t-\t88,88,88,88 94,97,92,94 94,94,94,94 94,94,94,94 94,94,94,94 "
    "94,94,94,94 94,94,94,94 94,94,94,94 94,94,94,94 94,94,94,94 99"
    "\t0.1 buy=entry:lot:buy:3:lim95+stp90 | 9.1 settle=close_all"
    "\t1:buy:+3@94:sl\t0,3,3,3,3,3,3,3,3,3\t0\t-\t-\tLLLLLLLLL\t-"
    "\t6115,6115,6115,6115,6115,6115,6115,6115,6115,6115\tFIFO\tyes\t0"
    "\t0.1:0:6115.00 1.1:3:6115.00 1.2:3:6115.00 2.1:3:6115.00 3.1:3:6115.00 "
    "4.1:3:6115.00 5.1:3:6115.00 6.1:3:6115.00 7.1:3:6115.00 8.1:3:6115.00 9.1:3:6115.00"
    "\t3@94>99:?/?\n";

// Reserve this exception for a missing or contradictory table entry.
// A reader that cannot decode a supplied value has failed the replay.
struct InvalidRecording : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

[[noreturn]] inline void recording_fault(const std::string& reason, const std::string& value) {
    throw InvalidRecording(reason + ", got '" + value + "'");
}

[[noreturn]] inline void invalid(const std::string& field, const std::string& value) {
    if (value.empty()) recording_fault("the recording is missing " + field, value);
    throw std::invalid_argument("reader expected " + field + ", got '" + value + "'");
}

inline Words split(const std::string& text, char delimiter);

inline std::string recording_name(const Words& row, std::size_t line) {
    if (row.size() < 3 || row[0].empty() || row[1].empty() || row[2].empty())
        return "line " + std::to_string(line);
    return row[0] + " " + row[1] + " n=" + row[2];
}

inline void check_fields(const Words& row, const Words& fields) {
    if (row.size() < fields.size())
        recording_fault("the recording is missing the column " + fields[row.size()],
                        std::to_string(row.size()) + " fields");
    if (row.size() > fields.size())
        invalid(std::to_string(fields.size()) + " fields", std::to_string(row.size()));
    for (std::size_t i = 0; i < row.size(); ++i)
        if (row[i].empty()) recording_fault("the recording has an empty " + fields[i] + " field", row[i]);
}

struct TableCounts {
    std::size_t read = 0, equal = 0, different = 0;
    std::map<std::string, std::size_t> reasons;
    std::map<std::string, std::string> listed;
    std::size_t unlisted = 0;

    bool load_ceiling(const std::string& table) {
        const std::string source = __FILE__;
        const auto path = source.substr(0, source.find_last_of("/\\") + 1) + "order_not_compared.tsv";
        std::ifstream input(path);
        std::string line;
        std::size_t n = 0;
        while (std::getline(input, line)) {
            ++n;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (n == 1 && line == "table\trecording\treason") continue;
            const auto fields = split(line, '\t');
            if (n == 1 || fields.size() != 3 || std::find(fields.begin(), fields.end(), "") != fields.end() ||
                (fields[0] == table && !listed.emplace(fields[1], fields[2]).second)) {
                std::cout << "NOT COMPARED " << path << ':' << n
                          << ": expected table, recording and reason once, got '" << line << "'\n";
                return false;
            }
        }
        if (!n || input.bad() || !input.eof()) {
            std::cout << "NOT COMPARED " << path << ": expected complete ceiling with header, got "
                      << n << " lines, read error=" << (input.bad() || !input.eof()) << '\n';
            return false;
        }
        return true;
    }

    void compared(const std::string& table, const std::string& recording) const {
        const auto entry = listed.find(recording);
        if (entry != listed.end())
            std::cout << table << ": " << recording << ": now compared, remove from the list ("
                      << entry->second << ")\n";
    }

    void not_compared(const std::string& where, const std::string& recording, std::string reason) {
        std::cout << "NOT COMPARED " << where << ": " << recording << ": " << reason << '\n';
        if (!listed.count(recording)) {
            ++unlisted;
            std::cout << "FAIL unlisted recording " << recording << ": " << reason << " at " << where << '\n';
        }
        // Keep the offending value on the row, not in the grouping key.
        const auto got = reason.find(", got '");
        if (got != std::string::npos) reason.resize(got);
        std::replace(reason.begin(), reason.end(), '\n', ' ');
        ++reasons[reason];
    }

    void failed(const std::string& where, const std::string& recording, const std::exception& error) {
        ++different;
        std::cout << "FAIL " << where << ": " << recording << ": " << error.what() << '\n';
    }

    bool summary(const std::string& path) const {
        const auto skipped = read - equal - different;
        if (skipped > listed.size())
            std::cout << "FAIL " << path << ": " << skipped << " not compared exceeds ceiling "
                      << listed.size() << '\n';
        std::cout << "table " << path << ": " << read << " programs, " << equal << " equal, "
                  << different << " different, " << skipped << " not compared (";
        if (reasons.empty()) std::cout << "none";
        const char* separator = "";
        for (const auto& reason : reasons) {
            std::cout << separator << reason.first << ": " << reason.second;
            separator = "; ";
        }
        std::cout << ")\n";
        return !unlisted && skipped <= listed.size();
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
// The example is a settlement table: its header and one program row.
template<class Replay>
bool check_money_outcomes(Replay replay, bool expect_extra_fill_success = false,
                          const std::string& example = money_trade_example) {
    std::istringstream sample(example);
    std::string header, line;
    std::getline(sample, header);
    std::getline(sample, line);
    const auto original = split(line, '\t');
    const auto check = [&](const Words& row, const std::string& name, bool success,
                           const std::string& totals, const std::string& detail,
                           const std::string& diagnostic = "", std::size_t copies = 1) {
        std::string text = header + "\n";
        for (std::size_t i = 0; i < copies; ++i) text += join(row, "\t") + "\n";
        std::istringstream input(text);
        std::ostringstream output;
        const auto passed = [&] {
            struct Restore {
                std::streambuf* saved;
                ~Restore() { std::cout.rdbuf(saved); }
            } restore{std::cout.rdbuf(output.rdbuf())};
            return replay(input, name);
        }();
        const auto summary = "table " + name + ": " + std::to_string(copies) + " programs, 0 equal, " + totals;
        const auto report = output.str();
        if (passed == success && report.find(summary) != std::string::npos &&
            report.find(detail) != std::string::npos && report.find(diagnostic) != std::string::npos) return true;
        std::cout << "FAIL " << name << ": expected success=" << success << ", " << summary << " and " << detail
                  << " " << diagnostic << "; got success=" << passed << "\n" << report;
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
    const auto recording = original.at(0) + " " + original.at(1) + " n=" + original.at(2);
    const bool window = check(outside, "recorded fill outside window", false,
                              "0 different, 1 not compared", "NOT COMPARED recorded fill outside window:2",
                              "FAIL unlisted recording " + recording + ": recorded fill outside the window");
    const bool ceiling = check(outside, "repeated recording", false,
                               "0 different, 2 not compared", "NOT COMPARED repeated recording:3",
                               "FAIL repeated recording: 2 not compared exceeds ceiling 0", 2);

    // A leading plus is a valid number even though from_chars rejects it.
    auto positive = original;
    positive.at(4).insert(0, "+");
    const bool parser = check(positive, "signed cap", false, "1 different, 0 not compared",
                              positive.at(4));
    return balance && extra && window && ceiling && parser;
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

// The line is the physical line in the program table, including its header.
// Lot names follow opening order, independently of the order of trade pieces.
class SeedPrices {
    std::string table_;
    std::map<std::size_t, std::map<std::string, double>> rows_;

public:
    bool load(const std::string& table) {
        table_ = table;
        const auto path = table + ".seed.tsv";
        std::ifstream input(path);
        if (!input && errno == ENOENT) return true;
        std::string text;
        std::size_t n = 0;
        while (std::getline(input, text)) {
            ++n;
            if (!text.empty() && text.back() == '\r') text.pop_back();
            if (n == 1 && text == "line\tlot\tentry_price") continue;
            const auto fields = split(text, '\t');
            std::size_t line{};
            double price{};
            if (n == 1 || fields.size() != 3 || !parse_number(fields[0], line) ||
                line < 2 || fields[1].empty() || !parse_number(fields[2], price) ||
                !rows_[line].emplace(fields[1], price).second) {
                std::cout << "NOT COMPARED " << path << ':' << n
                          << ": expected line, lot and entry_price once, got '" << text << "'\n";
                return false;
            }
        }
        if (!n || input.bad() || !input.eof()) {
            std::cout << "NOT COMPARED " << path << ": expected complete seed table with header, got "
                      << n << " lines, read error=" << (input.bad() || !input.eof()) << '\n';
            return false;
        }
        return true;
    }

    const std::map<std::string, double>& on_line(std::size_t line) const {
        static const std::map<std::string, double> empty;
        const auto row = rows_.find(line);
        return row == rows_.end() ? empty : row->second;
    }

    std::vector<double> for_lots(std::size_t line, std::size_t count) const {
        std::vector<double> prices;
        const auto& row = on_line(line);
        if (row.empty()) return prices;
        for (std::size_t i = 1; i <= count; ++i) {
            const auto name = "S" + std::to_string(i);
            const auto price = row.find(name);
            if (price == row.end())
                throw InvalidRecording(table_ + ":" + std::to_string(line) +
                                       ": expected entry price for " + name + ", got no seed row");
            prices.push_back(price->second);
        }
        return prices;
    }
};

// A lot can appear on several closed pieces and on a remaining open piece.
template<class Snapshot>
void entry_prices(Snapshot& side, const std::map<std::string, double>& openings) {
    if (!side.trades || openings.empty()) return;
    for (auto& trade : *side.trades) {
        const auto found = openings.find(trade.entry);
        if (found != openings.end()) trade.entry_price = found->second;
    }
}

// Both possible fill points belong to setup: the sending close and the
// following open. The last open needs a bar before the program starts.
template<class Bar>
void price_seed_bars(std::vector<Bar>& bars, std::size_t first, const std::vector<double>& prices) {
    for (std::size_t i = 0; i < prices.size(); ++i) {
        auto& send = bars[first + i];
        auto& fill = bars[first + i + 1];
        send.close = fill.open = prices[i];
        send.high = std::max(send.open, send.close);
        send.low = std::min(send.open, send.close);
        fill.high = std::max(fill.open, fill.close);
        fill.low = std::min(fill.open, fill.close);
    }
}

inline bool same_units(double recorded, const std::string& played) {
    double units{};
    return parse_number(played, units) && recorded == units;
}

inline double signed_value(const std::string& text) {
    if (text.empty() || (text.front() != '+' && text.front() != '-')) return number<double>(text);
    return (text.front() == '-' ? -1 : 1) * number<double>(text.substr(1));
}

using Window = std::vector<pineforge::Bar>;

// A window with just one close before the calls and one after them
// sends all seeds together. Longer cycles reserve separate seed closes,
// a resting calculation and a final bar after cancellation.
struct ProgramCycle {
    std::size_t start = 0, calls = 0, cleanup = 0;
    bool later = false;

    ProgramCycle() = default;

    ProgramCycle(const Window& bars, std::size_t seeds, const std::string& resting,
                 std::size_t lists, bool wait) : later(wait) {
        constexpr std::size_t slots = 3;
        if (seeds > slots)
            recording_fault("expected at most " + std::to_string(slots) + " seeds", std::to_string(seeds));
        const auto count = bars.size();
        if (!later && count == lists + 2) {
            if (resting != "-") recording_fault("expected no resting calls before the first list", resting);
            start = calls = 1;
            cleanup = count - 1;
            return;
        }
        // Ordinary lists lead directly into cleanup. A later fill can
        // wait for more bars after the initial three slots and resting bar.
        const auto needed = (later ? slots : seeds) + 1 + lists + 2;
        if (count < needed)
            recording_fault("expected at least " + std::to_string(needed) +
                            " bars for separate seed and resting closes", std::to_string(count));
        cleanup = count - 2;
        calls = later ? slots + 1 : cleanup - lists;
        start = calls - 1;
    }

    bool together() const { return start != 0 && start == calls; }
    std::size_t seed_bar(std::size_t i) const { return together() ? 0 : i; }

    // Only the fill point belongs to the seed. Several orders sent at
    // one close must share one fill price, even with distinct lot ids.
    void price_seed_slots(Window& bars, const std::vector<double>& prices, bool on_close) const {
        for (std::size_t i = 0; i < prices.size(); ++i) {
            if (together() && i) {
                if (prices[i] != prices.front())
                    recording_fault("expected shared seed price " + std::to_string(prices.front()),
                                    std::to_string(prices[i]));
                continue;
            }
            auto& bar = bars[seed_bar(i) + (on_close ? 0 : 1)];
            (on_close ? bar.close : bar.open) = prices[i];
            bar.high = std::max(bar.high, prices[i]);
            bar.low = std::min(bar.low, prices[i]);
        }
    }
};

inline double price_distance(const std::string& distance, double base, bool fixed, bool later) {
    if (distance == "far") return -base * (fixed ? 0.04 : 0.05);
    if (fixed && distance.empty()) return later ? -base * 0.002 : 0;
    if (fixed && distance == "1") return base * 0.008;
    if (fixed && distance == "2") return base * 0.01;
    return number<double>(distance);
}

// The table numbers cycles independently in each set. Neither the
// table's row number nor the test class is part of the key.
class ProgramBars {
    std::map<std::pair<std::string, std::string>, Window> windows_;

public:
    bool load(const std::string& table) {
        const auto path = table + ".bars.tsv";
        std::ifstream input(path);
        if (!input && errno == ENOENT) return true;
        const std::string header = "set\tn\tk\ttime\topen\thigh\tlow\tclose";
        std::string line;
        std::size_t line_number = 0;
        try {
            while (std::getline(input, line)) {
                ++line_number;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line_number == 1) {
                    if (line != header) recording_fault("expected " + header, line);
                    continue;
                }
                const auto fields = split(line, '\t');
                if (fields.size() != 8 || fields[0].empty() || fields[1].empty())
                    recording_fault("expected eight bar fields with a set and number", line);
                auto& window = windows_[{fields[0], fields[1]}];
                if (number<std::size_t>(fields[2]) != window.size())
                    recording_fault("expected bar " + std::to_string(window.size()), line);
                const auto time = number<std::int64_t>(fields[3]);
                if (!window.empty() && time <= window.back().timestamp)
                    recording_fault("expected time after " + std::to_string(window.back().timestamp), line);
                const pineforge::Bar bar{signed_value(fields[4]), signed_value(fields[5]),
                                         signed_value(fields[6]), signed_value(fields[7]), 1, time};
                if (bar.low > std::min(bar.open, bar.close) || bar.high < std::max(bar.open, bar.close))
                    recording_fault("expected open and close inside low and high", line);
                window.push_back(bar);
            }
            if (input.bad() || !input.eof() || windows_.empty())
                recording_fault("expected a complete nonempty bars file", std::to_string(line_number) + " lines");
        } catch (const std::exception& error) {
            std::cout << "NOT COMPARED " << path << ':' << line_number << ": " << error.what() << '\n';
            return false;
        }
        return true;
    }

    const Window* find(const Words& row) const {
        const auto it = windows_.find({row[0], row[2]});
        return it == windows_.end() ? nullptr : &it->second;
    }
};

// Add a source to the program print without changing other table formats
// or the trade comparison in Record::json.
class ProgramRow {
    const char* path_;
    trade_print::Record record_;

public:
    const char* status = "not played";
    const char* grade = "NOT COMPARED";
    const char* bars = nullptr;

    template<class Save>
    void capture(Save save) noexcept {
        if (!path_ || !*path_) return;
        try {
            save(record_);
        } catch (...) {
            path_ = nullptr;
        }
    }

    ProgramRow(const char* test, const std::string& name, const char* player, std::size_t line,
               const Words* row, const char* path) : path_(path) {
        capture([&](auto& out) {
            out.test = test;
            out.table = name;
            out.player = player;
            out.line = line;
            out.program = recording_name(*row, line);
        });
    }

    void error(const char* message) {
        capture([&](auto& out) { out.reason = message; });
    }

    ~ProgramRow() {
        capture([&](auto& out) {
            auto json = out.json(status, grade);
            if (bars) json.insert(1, "\"bars\":" + trade_print::quote(bars) + ",");
            std::ofstream(path_, std::ios::app) << json;
        });
    }
};

using Moment = std::pair<std::size_t, std::size_t>;

inline Moment moment(const std::string& text, std::size_t bars) {
    const auto parts = split(text, '.');
    if (parts.size() != 2) invalid("bar.calculation", text);
    Moment at{number<std::size_t>(parts[0]), number<std::size_t>(parts[1])};
    if (at.first >= bars || !at.second)
        recording_fault("the calculation is outside the recorded bars or starts at zero", text);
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
        if (!(input >> token)) recording_fault("the call list has no calculation stamp", list);
        const auto at = moment(token, bars);
        const auto prefix = stamp(at) + ":";
        if (!calculations.empty() &&
            std::none_of(calculations.begin(), calculations.end(), [&](const std::string& reading) {
                return reading.compare(0, prefix.size(), prefix) == 0;
            }))
            recording_fault("the calls have no corresponding recorded calculation", token);
        if (!(input >> token)) recording_fault("the calculation has an empty call list", list);
        do {
            // A group adds a second '=' to a named call.
            const auto end = token.find('=');
            if (end == std::string::npos) {
                if (token != "cancel_all" && token.find("cancel:") != 0 &&
                    token.find("cancel_close:") != 0) invalid("name=call or cancellation", token);
                send(at, "-", token);
            } else {
                if (!end || end + 1 == token.size())
                    recording_fault("the recorded call is missing its name or body", token);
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
    if (pair.size() != 2) invalid("group", word);
    if (pair[1].empty()) recording_fault("the recorded group name is empty", word);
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
                if (!std::isnan(field)) recording_fault("the recording repeats a price or distance", spec);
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
            recording_fault("the recorded trail lacks its start or offset", spec);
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
                if (at.first != 0) recording_fault("the first bar has no recorded calculation", reading);
                first = at.second;
            }
            expected.calculations.push_back(stamp(at) + ":" + decimal(signed_value(parts[1]))
                                            + ":" + decimal(signed_value(parts[2])));
        }
        if (!has_readings()) recording_fault("the calculation readings are absent", row[21]);
        if (row[17] != "-") {
            const auto values = split(row[17], ',');
            if (values.size() != bars)
                recording_fault("the number of closing balances differs from the recorded bars", row[17]);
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
    if (!n) recording_fault("the recorded close line is zero", line);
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

// Decode the table's step before playing. Only the number of whole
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
    const auto slot = (hash ^ (hash >> 16)) & (pineforge::order_machine::State::places_for(count) - 1);
    return slot * count + younger;
}

} // namespace order_words
