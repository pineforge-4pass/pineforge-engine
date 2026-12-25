#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A Monday can open on Saturday, or on Friday's evening, and it is over with its own close all the same: "with
// lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). Here the
// exchange's daily bars end with such a Monday, so no later stamp ends its bar. And one session of the data, of which
// nobody has told the run, has a bar of its own: a Saturday, or Friday's evening. By that one the run sees that each
// bar of the file lasts from its stamp to the next one. The last one lasts up to Monday's close, and no chart bar of
// the weekend shows it. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char zone[] = "Asia/Dubai";  // four hours ahead of UTC, all year

// A date is a day of January 2029, whose first one is a Monday. The 36th is Monday, 5 February.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr Stamp at(int date, int hour) { return ((before_january + date) * 24 + hour - 4) * 3'600'000; }
constexpr int weekday(int date) { return (date + 6) % 7; }  // 0 is a Monday
constexpr int last = 36;

std::string when(Stamp time) {
    constexpr const char* names[]{"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    const auto hours = (time - at(0, 0)) / 3'600'000;
    const int date = static_cast<int>(hours / 24);
    return std::string(names[weekday(date)]) + ' ' + std::to_string(date) + ' '
        + std::to_string(100 + hours % 24).substr(1) + ":00";
}

struct Piece {
    int date, from, until;  // in hours
};
using Day = std::vector<Piece>;  // what one bar of the file holds

struct Market {
    const char *name, *hours;
    std::vector<Day> days;
};

// Monday trades on Saturday and on Sunday, too. Saturday the 13th has a bar of its own.
Market weekends() {
    Market market{"a Monday from Saturday on", "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2", {}};
    for (int date = 8; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        const Piece saturday{date - 2, 10, 18}, sunday{date - 1, 10, 18}, own{date, 7, 22};
        if (weekday(date)) {
            market.days.push_back({own});
        } else if (date == 15) {
            market.days.push_back({saturday});
            market.days.push_back({sunday, own});
        } else {
            market.days.push_back({saturday, sunday, own});
        }
    }
    return market;
}

// Each date has the evening of the one before, and Monday has Friday's. Those of the 12th and of the 19th have a bar
// of their own. A comma or a U can join the evening to the day.
Market evenings(const char* name, const char* hours) {
    Market market{name, hours, {}};
    for (int date = 9; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        const Piece evening{date - (weekday(date) ? 1 : 3), 19, 23}, own{date, 7, 18};
        if (date == 15 || date == 22) {
            market.days.push_back({evening});
            market.days.push_back({own});
        } else {
            market.days.push_back({evening, own});
        }
    }
    return market;
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<double> reads;  // the close that "D" shows on each chart bar

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown_ = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(shown_); }

    double shown_ = 0;
};

bool right(const Market& market) {
    std::vector<Bar> chart, file;  // bars of one hour, with their number for a price, and the exchange's own days
    std::vector<std::size_t> ends;  // the last chart bar of each day
    for (const auto& day : market.days) {
        const auto first = chart.size();
        for (const auto& piece : day)
            for (int hour = piece.from; hour < piece.until; ++hour) {
                const auto price = static_cast<double>(chart.size() + 1);
                chart.push_back({price, price, price, price, 1, at(piece.date, hour)});
            }
        const Bar &open = chart[first], &close = chart.back();
        file.push_back({open.open, close.close, open.open, close.close, static_cast<double>(chart.size() - first),
                        open.timestamp});
        ends.push_back(chart.size() - 1);
    }
    Script script(market.hours);
    const bool taken = script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.reads.size() != chart.size()) {
        std::cerr << "FAIL " << market.name << ": expected " << chart.size() << " chart bars without an error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::string words;
    std::size_t ended = 0, wrong = 0;
    double want = 0;
    for (std::size_t bar = 0; bar < chart.size(); ++bar) {
        if (ended < ends.size() && ends[ended] == bar) want = chart[ends[ended++]].close;
        if (script.reads[bar] == want) continue;
        if (++wrong <= 4)
            words += "\n    " + when(chart[bar].timestamp) + ", bar " + std::to_string(bar + 1)
                + ": expected the close of bar " + std::to_string(static_cast<int>(want)) + ", got that of bar "
                + std::to_string(static_cast<int>(script.reads[bar]));
    }
    if (!wrong) return true;
    std::cerr << "FAIL " << market.name << ": " << wrong << " of " << chart.size() << " bars" << words << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market :
         {weekends(),
          evenings("a Monday from Friday's evening on", "1900F-2300F,0700-1800:3456|1900F3-2300F3,0700-1800:2"),
          evenings("a Monday joined to Friday's evening", "1900F-2300FU0700-1800:3456|1900F3-2300F3U0700-1800:2")})
        ok = right(market) && ok;
    return ok ? 0 : 1;
}
