#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// calc_bars_count counts the bars of the requested timeframe, also where one of them holds several
// days, weeks or months:
//
//   request.security(syminfo.tickerid, "3M", [open, close, bar_index], calc_bars_count = 2)
//
// reads the last two quarters, not the last two months. The bar that forms on the last chart bar
// counts. The first one that the request reads is bar 0, and before it there is nothing. An array
// from a lower timeframe has the last bars of that timeframe in the same way, wherever the chart
// bars part them. The market trades from Monday to Friday, trading day n has the price n, and no
// other day is off. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp opening(Stamp date) { return (date * 1440 + 570) * 60'000; }  // 09:30
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // day 4 of 1970 was a Monday
int year_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).year); }

constexpr Stamp first_date = on(2029, 1, 1);

struct File {
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
};
File daily_until(Stamp last) {
    File file;
    for (auto date = first_date; date <= last; ++date) {
        if (!trades(date)) continue;
        file.dates.push_back(date);
        const double price = static_cast<double>(file.dates.size());
        file.rows.push_back({price, price, price, price, 1, opening(date)});
    }
    return file;
}

struct Host : source::PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
    }
};

bool accepted(const Host& host, const char* name, std::size_t bars, std::size_t expected) {
    if (host.last_run_status() == 0 && host.last_error().empty() && bars == expected) return true;
    std::cerr << "NOT COMPARED " << name << ": expected " << expected << " bars without an error, got " << bars
              << ", '" << host.last_error() << "'\n";
    return false;
}

// ---- values -----------------------------------------------------------------

// The first dates of the last two bars on a daily chart that ends on Thursday, 13 November 2031.
// All second ones go on behind it.
struct Request {
    const char* timeframe;
    Stamp first, second;
};
const Request requests[]{
    // That Thursday is trading day 227 of its year: two days count from the 225th and the
    // 227th on, three days from the 223rd and the 226th on.
    {"2D", on(2031, 11, 11), on(2031, 11, 13)},
    {"3D", on(2031, 11, 7), on(2031, 11, 12)},
    {"W", on(2031, 11, 3), on(2031, 11, 10)},
    // The year's first Monday is the 6th of January, 44 weeks before the 10th of November.
    {"2W", on(2031, 10, 27), on(2031, 11, 10)},
    {"M", on(2031, 10, 1), on(2031, 11, 3)},
    {"2M", on(2031, 9, 1), on(2031, 11, 3)},
    {"3M", on(2031, 7, 1), on(2031, 10, 1)},
    {"6M", on(2031, 1, 1), on(2031, 7, 1)},
    {"12M", on(2030, 1, 1), on(2031, 1, 1)},
};
constexpr std::size_t count = std::size(requests);

struct Shown {
    double open = 0, close = 0;
    std::int64_t number = -1;
    bool operator==(const Shown& s) const { return open == s.open && close == s.close && number == s.number; }
};
std::ostream& operator<<(std::ostream& out, const Shown& s) {
    return out << s.open << " to " << s.close << ", bar " << s.number;
}

// Each request without lookahead and with it, known before the run and made during it.
struct Values final : Host {
    static constexpr std::size_t kinds = 4;
    std::vector<std::array<Shown, count * kinds>> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            for (const bool ahead : {false, true}) {
                const int id = static_cast<int>(i * kinds + (ahead ? 1 : 0));
                register_security_eval(id, requests[i].timeframe, input_tf_, ahead, false);
                limit_security_bars(id, 2);
            }
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        auto& shown = now_[static_cast<std::size_t>(id)];
        shown = {bar.open, bar.close, shown.number + (security_series_slot_is_new(id) ? 1 : 0)};
    }
    void on_source_bar(const Bar& bar) override {
        const auto row = static_cast<std::uint64_t>(reads.size());
        for (std::size_t i = 0; i < count; ++i)
            for (const bool ahead : {false, true}) {
                const auto at = i * kinds + (ahead ? 3 : 2);
                auto& cursor = cursors_[at];
                if (!cursor)
                    cursor.emplace(make_runtime_security_cursor(requests[i].timeframe, ahead, false, false, false, 2));
                cursor->feed({bar, row, row + 1}, [&](const Bar& requested, bool) {
                    now_[at] = {requested.open, requested.close, cursor->requested_index};
                }, [] {});
            }
        reads.push_back(now_);
    }

private:
    std::array<Shown, count * kinds> now_{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, count * kinds> cursors_;
};

bool check_values() {
    const auto file = daily_until(on(2031, 11, 13));
    Values host;
    host.run(file.rows.data(), static_cast<int>(file.rows.size()), "1D", "1D");
    if (!accepted(host, "values", host.reads.size(), file.rows.size())) return false;
    const auto row_of = [&](Stamp date) {
        return static_cast<std::size_t>(std::lower_bound(file.dates.begin(), file.dates.end(), date)
                                        - file.dates.begin());
    };
    bool ok = true;
    for (std::size_t at = 0; at < count * Values::kinds; ++at) {
        const auto& request = requests[at / Values::kinds];
        const bool ahead = at % 2 != 0, chosen = at % Values::kinds > 1;
        const auto first = row_of(request.first), second = row_of(request.second);
        const Shown whole{file.rows[first].open, file.rows[second - 1].close, 0};
        const Shown forming{file.rows[second].open, file.rows.back().close, 1};
        for (std::size_t row = 0; row < file.rows.size(); ++row) {
            Shown want;
            if (ahead && row >= second) want = forming;
            else if (row >= (ahead ? first : second - 1)) want = whole;
            if (host.reads[row][at] == want) continue;
            std::cerr << "FAIL \"" << request.timeframe << '"' << (ahead ? ", lookahead" : "")
                      << (chosen ? ", made during the run" : "") << ", on trading day " << row + 1 << ": expected "
                      << want << "; got " << host.reads[row][at] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// ---- arrays -----------------------------------------------------------------

constexpr const char* lower[]{"2D", "3D", "M", "2M", "3M", "6M"};

// The bars of a lower timeframe in three years, each with its first and its last price.
struct Element {
    int year;
    double open, close;
};
std::vector<Element> elements(const std::string& timeframe, const File& file) {
    const bool days = timeframe.back() == 'D';
    const int length = timeframe.size() > 1 ? timeframe[0] - '0' : 1;
    std::vector<Element> all;
    int before = -1, of_year = 0;
    for (std::size_t row = 0; row < file.rows.size(); ++row) {
        const int year = year_of(file.dates[row]);
        const bool new_year = all.empty() || all.back().year != year;
        of_year = new_year ? 0 : of_year + 1;
        const auto month = static_cast<int>(native_calendar::native_civil_date(file.dates[row]).month) - 1;
        const int key = (days ? of_year : month) / length;
        if (new_year || key != before) all.push_back({year, file.rows[row].open, 0});
        all.back().close = file.rows[row].close;
        before = key;
    }
    return all;
}

// On a yearly chart: the arrays known before the run, then the same ones made during it.
struct Arrays final : Host {
    using Array = std::vector<double>;
    static constexpr std::size_t sites = std::size(lower);
    const File& file;
    const std::array<double, sites> limits;
    std::vector<std::array<Array, 2 * sites>> reads;

    Arrays(const File& rows, const std::array<double, sites>& bars) : file(rows), limits(bars) {}

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < sites; ++i) {
            register_security_lower_tf_eval(static_cast<int>(i), lower[i], input_tf_);
            limit_security_bars(static_cast<int>(i), limits[i]);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool shown) override {
        if (!shown) return;
        auto& array = now_[static_cast<std::size_t>(id)];
        if (security_lower_tf_sub_bar_index(id) == 0) array.clear();
        array.insert(array.end(), {bar.open, bar.close});
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)].clear(); }
    void on_source_bar(const Bar&) override {
        const auto end = chart_time_close();
        auto next = next_;
        for (std::size_t i = 0; i < sites; ++i) {
            auto& cursor = cursors_[i];
            auto& array = now_[sites + i];
            if (!cursor) cursor.emplace(make_runtime_security_cursor(lower[i], false, false, true, false, limits[i]));
            for (next = next_; next < file.rows.size() && file.rows[next].timestamp < end; ++next)
                cursor->feed({file.rows[next], next, next + 1}, [&](const Bar& bar, bool complete) {
                    if (complete) array.insert(array.end(), {bar.open, bar.close});
                }, [&] { array.clear(); });
        }
        next_ = next;
        reads.push_back(now_);
    }

private:
    std::array<Array, 2 * sites> now_;
    std::array<std::optional<source::PineRuntimeSecurityCursor>, sites> cursors_;
    std::size_t next_ = 0;
};

bool check_arrays() {
    const auto file = daily_until(on(2031, 12, 31));
    std::array<std::vector<Element>, Arrays::sites> all;
    std::array<double, Arrays::sites> limits{};
    for (std::size_t i = 0; i < Arrays::sites; ++i) {
        all[i] = elements(lower[i], file);
        // All bars of the last year, and the last one of the year before. Its December begins
        // on a Sunday, so that month opens on the 2nd.
        limits[i] = 1 + static_cast<double>(std::count_if(all[i].begin(), all[i].end(),
            [](const Element& element) { return element.year == 2031; }));
    }
    Arrays host(file, limits);
    host.run(file.rows.data(), static_cast<int>(file.rows.size()), "1D", "12M");
    if (!accepted(host, "arrays", host.reads.size(), 3)) return false;
    bool ok = true;
    for (std::size_t at = 0; at < 2 * Arrays::sites; ++at) {
        const auto& bars = all[at % Arrays::sites];
        const auto left_out = bars.size() - static_cast<std::size_t>(limits[at % Arrays::sites]);
        for (std::size_t year = 0; year < host.reads.size(); ++year) {
            Arrays::Array want;
            for (auto n = left_out; n < bars.size(); ++n)
                if (bars[n].year == 2029 + static_cast<int>(year))
                    want.insert(want.end(), {bars[n].open, bars[n].close});
            const auto& got = host.reads[year][at];
            if (got == want) continue;
            const auto edges = [](const Arrays::Array& array) {
                return std::to_string(array.size() / 2) + " elements"
                    + (array.empty() ? "" : " from " + std::to_string(static_cast<int>(array.front())) + " to "
                                                + std::to_string(static_cast<int>(array.back())));
            };
            std::cerr << "FAIL array of \"" << lower[at % Arrays::sites] << '"'
                      << (at < Arrays::sites ? "" : ", made during the run") << ", chart bar of " << 2029 + year
                      << ": expected " << edges(want) << "; got " << edges(got) << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const bool values = check_values(), arrays = check_arrays();
    return values && arrays ? 0 : 1;
}
