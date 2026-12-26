#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A market trades from 09:00 to 12:00 and from 13:00 to 17:00. For one Tuesday the run is told 0930-1130,1330-1700, so
// the rows of an hour open at 09:30 and at 10:30 there, and then at 13:30. The usual opening at 11:00 lies inside the
// second of these rows, and no row begins with it. "With lookahead off, a chart bar sees the last period that has
// ended by the chart bar's end" (docs/pages/mtf.md). So with the row of 10:30 a live run shows the two hours and the
// four hours that end at 11:30, as a finished one does. "A comma begins a new count" (the same page): each of the two
// parts has bars of its own, and the last one ends with it. The hours, the dates and the prices are made up: the k-th
// row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A date is a day of January 2029, whose first one is a Monday. The clocks are those of UTC.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr int first = 9, tuesday = 16, last = 18;  // a Tuesday, a Thursday
constexpr int asked[]{120, 240};                   // the minutes of each request
using Shown = std::array<double, std::size(asked)>;

struct Part {
    int opens, closes;  // in minutes
};

struct Script final : source::PineStrategyHost {
    std::vector<Shown> reads;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), std::to_string(asked[i]), input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override { reads.push_back(shown_); }

    Shown shown_{};
};
}  // namespace

int main() {
    std::vector<Bar> rows;
    std::vector<Shown> wanted;
    Shown shown{};
    for (int date = first; date <= last; ++date) {
        if ((date + 6) % 7 > 4) continue;
        const Part usual[]{{540, 720}, {780, 1020}}, own[]{{570, 690}, {810, 1020}};
        for (const Part& part : date == tuesday ? own : usual)
            for (int opens = part.opens; opens < part.closes; opens += 60) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, ((before_january + date) * 1440 + opens) * 60'000});
                const int closes = std::min(opens + 60, part.closes);
                for (std::size_t i = 0; i < std::size(asked); ++i)
                    if ((closes - part.opens) % asked[i] == 0 || closes == part.closes) shown[i] = price;
                wanted.push_back(shown);
            }
    }
    bool ok = true;
    for (const bool live : {false, true}) {
        Script script;
        script.set_syminfo_type("futures");
        script.set_syminfo_timezone("UTC");
        script.set_syminfo_session("0900-1200,1300-1700:23456");
        const bool ready = script.add_session_correction(20290100 + tuesday, "0930-1130,1330-1700");
        if (live) {
            std::size_t taken = 1;
            if (script.stream_begin(rows.data(), static_cast<int>(taken), "60", "60"))
                while (taken < rows.size() && script.stream_push_bar(rows[taken])) ++taken;
        } else {
            script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
        }
        const std::string name = live ? "FAIL a live run" : "FAIL a finished run";
        if (!ready || !script.last_error().empty() || script.reads.size() != rows.size()) {
            std::cerr << name << ": expected " << rows.size() << " bars, got " << script.reads.size() << ", '"
                      << script.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (std::size_t row = 0; row < rows.size(); ++row)
            for (std::size_t i = 0; i < std::size(asked); ++i) {
                if (script.reads[row][i] == wanted[row][i]) continue;
                const auto minutes = rows[row].timestamp / 60'000 - before_january * 1440;
                std::cerr << name << ", " << asked[i] << " minutes, minute " << minutes % 1440 << " of January "
                          << minutes / 1440 << ": expected " << wanted[row][i] << ", got " << script.reads[row][i]
                          << '\n';
                ok = false;
            }
    }
    return ok ? 0 : 1;
}
