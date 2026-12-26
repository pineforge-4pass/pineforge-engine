#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Someone can write the exchange's days to a file, each with the time at which it opens, and make weeks and months of
// them. With pandas a week goes from one Monday's midnight to the next then, and bears the first of the two. A month
// goes from one 1st to the next. Where a day opens on an evening in front of its date, that Monday's day has opened
// already. So the week begins with the Tuesday and ends with the Monday behind it. By its date alone it looks like the
// exchange's own week, whose first day has opened on that Monday, and which is over on the Friday.
//
// Beside days off such a week can come too early or too late, so the run warns of the file (`days_cut_elsewhere`,
// docs/pages/report-schema.md). Weeks of the exchange's own with the same stamps give no warning. Nor do such weeks and
// months that bear the date on whose evening each of them opens, though behind a Friday off that nobody has told one of
// them looks like the others: the Thursday lies in its week by the hours, and the week doesn't open with that day.
//
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). The
// k-th row trades at k, so a close says with which row its period ends. The hours, the dates and the prices are made
// up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2036, month, day); }
constexpr Stamp from = on(7, 7), until = on(10, 31);  // a Monday and a Friday, and no 1st between them on a weekend
constexpr Stamp friday_off = on(8, 29);               // the last one of its month
constexpr std::array units{"1D", "1W", "1M"};
using Numbers = std::array<Stamp, units.size()>;  // of the day, the week and the month of a row

struct Market {
    const char *hours, *zone;
    int ahead;             // of UTC, in minutes
    bool night_on_friday;  // whether Monday's night trades on the Friday's evening or on the Sunday's
    std::array<std::array<int, 2>, 2> parts;  // in minutes from a midnight: the evening's for the night, the date's
};
constexpr Market markets[]{{"1800-1700:23456", "UTC", 0, false, {{{1080, 1440}, {0, 1020}}}},
                           {"1600-0500,0800-1500:23456", "Etc/GMT-9", 540, true, {{{960, 1740}, {480, 900}}}}};

struct Script final : source::PineStrategyHost {
    struct Look {
        int row;  // the last one of the chart bar
        std::array<int, units.size()> shown;
    };
    std::vector<Look> looks;

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    std::array<int, units.size()> now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < units.size(); ++unit)
            register_security_eval(static_cast<int>(unit), units[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(unit)] = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar& bar) override { looks.push_back({static_cast<int>(bar.close), now_}); }
};

struct Data {
    std::vector<Bar> rows;
    std::vector<Numbers> numbers{Numbers{}};  // of the row that trades at this price, from 1 on
    std::array<std::vector<Bar>, units.size()> files;
};

// Weeks and months of the days' openings, or the exchange's own ones, by the trading dates. These bear their Monday and
// the 1st as well, or the date on whose evening they open, and then the Friday is off.
enum class Files { of_openings, own, own_by_evenings };

// `by_utc`: whether these dates are midnights by UTC or by the exchange's clock.
Data made(const Market& market, bool by_utc, Files files) {
    Data data;
    const bool own = files != Files::of_openings, by_evenings = files == Files::own_by_evenings;
    for (Stamp date = from, last = from - 3; date <= until; ++date) {
        if ((date + 3) % 7 > 4 || (by_evenings && date == friday_off)) continue;
        const Stamp evening = market.night_on_friday ? last : date - 1, counted = own ? date : evening;
        const auto civil = native_calendar::native_civil_date(counted);
        const Stamp monday = counted - (counted + 3) % 7;
        const Numbers its{date, monday, civil.year * 12 + civil.month}, before = data.numbers.back();
        const Stamp first_of_month = native_calendar::native_civil_days(civil.year, civil.month, 1);
        const Stamp clock = by_utc ? 0 : market.ahead;
        const Numbers stamps{evening * 1440 + market.parts[0][0] - market.ahead,
                             (by_evenings ? evening : monday) * 1440 - clock,
                             (by_evenings ? evening : first_of_month) * 1440 - clock};
        const auto first = static_cast<double>(data.rows.size() + 1);
        for (std::size_t part = 0; part < market.parts.size(); ++part)
            for (int at = market.parts[part][0]; at < market.parts[part][1]; at += 60) {
                const auto price = static_cast<double>(data.rows.size() + 1);
                const Stamp midnight = part ? date : evening;
                data.rows.push_back({price, price, price, price, 1, (midnight * 1440 + at - market.ahead) * minute});
                data.numbers.push_back(its);
            }
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            auto& file = data.files[unit];
            if (file.empty() || its[unit] != before[unit])
                file.push_back({first, first, first, first, 1, stamps[unit] * minute});
            file.back().high = file.back().close = static_cast<double>(data.rows.size());
        }
        last = date;
    }
    return data;
}

// The weeks beside the chart alone, or with the months and the days as well.
bool check(const Market& market, bool by_utc, bool with_days, const char* chart, Files files) {
    const Data data = made(market, by_utc, files);
    const bool own = files != Files::of_openings, by_evenings = files == Files::own_by_evenings;
    const auto asked = with_days ? units.size() : 2;
    Script script(market);
    bool ok = true;
    for (std::size_t unit = with_days ? 0 : 1; unit < asked; ++unit)
        ok = ok && script.set_native_security_feed(units[unit], data.files[unit].data(),
                                                   static_cast<int>(data.files[unit].size()));
    if (ok) script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", chart);
    const std::string name = std::string("[") + market.hours + (by_utc ? ", midnights by UTC" : ", its own midnights")
        + (with_days ? ", with months and days" : "") + (own ? ", the exchange's own" : "")
        + (by_evenings ? " by the evenings" : "") + ", a chart of " + chart + "] ";
    if (!ok || !script.last_error().empty() || script.looks.size() < 80) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t unit = 1; unit < asked && !by_evenings; ++unit) {  // beside a day off only the word is asked
        const auto number_of = [&](int row) { return data.numbers[static_cast<std::size_t>(row)][unit]; };
        int over = 0, row = 0;  // the last row of the period that has ended last
        for (const auto& look : script.looks) {
            // Behind the last row nothing says whether its period goes on. And the first one can have begun ahead of
            // the data.
            if (look.row == static_cast<int>(data.rows.size())) break;
            while (row < look.row)
                if (number_of(++row) != number_of(row + 1)) over = row;
            if (!over || number_of(over) == number_of(1) || look.shown[unit] == over) continue;
            std::cerr << "FAIL " << name << units[unit] << " on the bar that ends with row " << look.row
                      << ": expected the one that ends with row " << over << ", got row " << look.shown[unit] << '\n';
            ok = false;
            break;
        }
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const auto says = [&said](const char* words) { return said.find(words) != std::string::npos; };
    if (says("\"days_cut_elsewhere\"") != own && says("each week together by the dates on which its days open") != own)
        return ok;
    std::cerr << "FAIL " << name << "expected " << (own ? "no word" : "one word") << " of the weeks' days, got " << said
              << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool by_utc : {true, false})
            for (const char* const chart : {"60", "1D"}) {
                ok &= check(market, by_utc, false, chart, Files::own);
                for (const bool with_days : {false, true})
                    for (const Files files : {Files::of_openings, Files::own_by_evenings})
                        if (market.night_on_friday || !with_days) ok &= check(market, by_utc, with_days, chart, files);
            }
    return ok ? 0 : 1;
}
