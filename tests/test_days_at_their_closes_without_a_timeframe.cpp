#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Nobody has to tell the timeframe of a file or of its chart: the distance between the rows shows both. So a file of
// days that is stamped at the closes is read alike with a word and without one. On its own chart a day is over with its
// bar, a week with that of its Friday, a month with that of its last weekday, and three days with the same bar as where
// the file has the openings. And the run says that the days are stamped at a close (docs/pages/report-schema.md). With
// the openings the file is read alike, too, and nothing is said.
//
// The hours and the dates are made up. Every weekday trades, and the k-th day at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp first_day = native_calendar::native_civil_days(2030, 4, 1);  // a Monday, with which a month begins
constexpr int weeks = 14;
constexpr const char* units[]{"1D", "1W", "1M", "3D"};
using Shown = std::array<double, std::size(units)>;

struct Market {
    const char *name, *zone, *hours;
    int behind_utc, opens, closes;  // in minutes; a day opens and closes so far behind its midnight
};
constexpr Market markets[]{{"a share", "Etc/GMT+5", "0930-1600", 300, 570, 960},
                           {"a future with a night", "Etc/GMT+6", "1700-1600", 360, -420, 960}};

struct Script final : source::PineStrategyHost {
    std::vector<Shown> shown;

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    Shown now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(units); ++i)
            register_security_eval(static_cast<int>(i), units[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }
};

struct Result {
    std::vector<Shown> shown;
    std::string error;
    bool says = false;  // that the days are stamped at a close
};

Result run(const Market& market, bool at_closes, const std::string& input, const std::string& chart) {
    std::vector<Bar> rows;
    for (Stamp date = first_day; date < first_day + 7 * weeks; ++date) {
        if ((date + 3) % 7 > 4) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        const auto stamp = market.behind_utc + (at_closes ? market.closes : market.opens);
        rows.push_back({price, price, price, price, 1, date * whole_day + stamp * minute});
    }
    Script script(market);
    script.run(rows.data(), static_cast<int>(rows.size()), input, chart);
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    return {script.shown, script.last_error(), said.find("\"days_stamped_at_a_close\"") != std::string::npos};
}

bool check(const Market& market) {
    // Three days are counted from where the run begins them. The file with the openings and a word shows it.
    const auto openings = run(market, false, "1D", "1D");
    std::vector<Shown> right;
    Shown now{};
    std::size_t bar = 0, threes = 0;
    for (Stamp date = first_day; date < first_day + 7 * weeks && bar < openings.shown.size(); ++date) {
        const auto weekday = (date + 3) % 7;  // Monday is 0
        if (weekday > 4) continue;
        const auto month = native_calendar::native_civil_date(date).month;
        const auto next = native_calendar::native_civil_date(date + (weekday == 4 ? 3 : 1)).month;
        const double price = now[0] = static_cast<double>(bar + 1);
        if (weekday == 4) now[1] = price;
        if (month != next) now[2] = price;
        threes += openings.shown[bar][3] != now[3];
        now[3] = openings.shown[bar++][3];
        right.push_back(now);
    }
    if (right.size() != 5 * weeks || threes + 1 < right.size() / 3) {
        std::cerr << "NOT COMPARED " << market.name << ": " << right.size() << " bars with " << threes
                  << " ends of three days, '" << openings.error << "'\n";
        return false;
    }
    bool ok = true;
    for (const bool at_closes : {true, false})
        for (const char* input : {"1D", ""})
            for (const char* chart : {"1D", ""}) {
                const auto got = run(market, at_closes, input, chart);
                const std::string scene = std::string(market.name) + (at_closes ? ", closes" : ", openings")
                    + " for stamps, rows of '" + input + "', a chart of '" + chart + "'";
                if (!got.error.empty() || got.shown.size() != right.size() || got.says != at_closes) {
                    std::cerr << "FAIL " << scene << ": " << got.shown.size() << " bars, "
                              << (got.says ? "it says" : "it doesn't say") << " that they are stamped at a close, '"
                              << got.error << "'\n";
                    ok = false;
                }
                for (std::size_t unit = 0; unit < std::size(units); ++unit) {
                    std::size_t wrong = 0;
                    for (std::size_t row = 0; row < std::min(got.shown.size(), right.size()); ++row) {
                        if (got.shown[row][unit] == right[row][unit] || wrong++) continue;
                        std::cerr << "FAIL " << scene << ", " << units[unit] << " on bar " << row + 1 << ": expected "
                                  << right[row][unit] << ", got " << got.shown[row][unit] << '\n';
                    }
                    if (wrong) std::cerr << "    wrong on " << wrong << " of " << right.size() << " bars\n";
                    ok &= !wrong;
                }
            }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) ok &= check(market);
    return ok ? 0 : 1;
}
