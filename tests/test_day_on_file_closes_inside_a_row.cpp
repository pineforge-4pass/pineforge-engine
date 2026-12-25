#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

// A Monday opens on Saturday here. One Saturday has a bar of its own on file, of which nobody has told the run. By that
// one the run sees that each of the exchange's daily bars "lasts from its stamp to the next one", and "a request shows
// such a bar with its last price" (docs/pages/mtf.md). The rows have one hour, and the market closes at 21:30, inside
// the row of 21:00. A chart bar of a day that the run joins from these rows ends at 21:30, too. It holds the last row,
// so it shows its own day. So it does on the Wednesday that closes at 11:30, as the run is told. The hours, the dates
// and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A date is a day of January 2029, whose first one is a Monday. The place is four hours ahead of UTC, all year.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr Stamp at(int date, int hour) { return ((before_january + date) * 24 + hour - 4) * 3'600'000; }
constexpr int weekday(int date) { return (date + 6) % 7; }  // 0 is a Monday
constexpr int short_day = 24, last = 31;

struct Piece {
    int date, from, until;  // the hours of its first row and behind its last one
};

// What each bar of the file holds.
std::vector<std::vector<Piece>> days() {
    std::vector<std::vector<Piece>> found;
    for (int date = 8; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        const Piece saturday{date - 2, 10, 18}, sunday{date - 1, 10, 18}, own{date, 7, date == short_day ? 12 : 22};
        if (weekday(date)) {
            found.push_back({own});
        } else if (date == 15) {
            found.push_back({saturday});
            found.push_back({sunday, own});
        } else {
            found.push_back({saturday, sunday, own});
        }
    }
    return found;
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::pair<double, double>> bars;  // the close of each chart bar, and that of the day which "D" shows

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { bars.emplace_back(bar.close, shown_); }

    double shown_ = 0;
};
}  // namespace

int main() {
    std::vector<Bar> rows, file;  // the k-th row trades at k
    for (const auto& day : days()) {
        const auto first = rows.size();
        for (const auto& piece : day)
            for (int hour = piece.from; hour < piece.until; ++hour) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, at(piece.date, hour)});
            }
        const Bar& opens = rows[first];
        const double close = rows.back().close;
        file.push_back({opens.open, close, opens.open, close, close - opens.open + 1, opens.timestamp});
    }
    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("Asia/Dubai");
    script.set_syminfo_session("0700-2130:3456|1000F2-1800F2,1000F1-1800F1,0700-2130:2");
    const bool taken = script.add_session_correction(20290124, "0700-1130")
        && script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    // The hours count that Saturday for Monday, so the two can share one chart bar.
    if (!taken || !script.last_error().empty() || script.bars.size() + 1 < file.size()) {
        std::cerr << "FAIL: expected a chart bar for each day without an error, got " << script.bars.size() << " for "
                  << file.size() << " days and '" << script.last_error() << "'\n";
        return 1;
    }
    std::size_t wrong = 0;
    for (std::size_t bar = 0; bar < script.bars.size(); ++bar) {
        const auto [close, shown] = script.bars[bar];
        if (shown == close) continue;
        if (++wrong <= 4)
            std::cerr << "FAIL chart bar " << bar + 1 << ": expected its own day, which closes with row " << close
                      << ", got the one that closes with row " << shown << '\n';
    }
    if (wrong) std::cerr << "FAIL " << wrong << " of " << script.bars.size() << " chart bars show another day\n";
    return wrong ? 1 : 0;
}
