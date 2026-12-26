#include <pineforge/bar.hpp>

#include "../src/period_by_prices.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A file of days, weeks or months can bear dates and no times. The date can be that of the period itself, that of the
// evening on which it opens, or that of the day behind it, and only the prices tell which one it is
// (src/period_by_prices.hpp). They may say nothing, but never something wrong. The market, its dates and its prices are
// made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Rows = std::vector<Bar>;
using Answer = std::optional<int>;

constexpr Stamp hour = 3'600'000, day = 24 * hour;
constexpr Stamp first_monday = 21'921 * day;  // January 7, 2030
constexpr double tick = 0.25;

// The market trades from 9:00 to 16:00, Monday to Friday. Its days are numbered from the first Monday on, dates too.
constexpr int date_of(int number) { return number / 5 * 7 + number % 5; }
constexpr bool trades(int date) { return date % 7 < 5; }
constexpr int number_of(int date) { return date / 7 * 5 + date % 7; }

// The same numbers in each run of the test.
class Draw {
public:
    explicit Draw(std::uint32_t begin) : state_(begin) {}
    double upto(double most) {
        state_ = state_ * 1'664'525U + 1'013'904'223U;
        return static_cast<double>(state_ >> 8U) / 16'777'216.0 * most;
    }
    double ticks(int most) { return tick * static_cast<int>(upto(2 * most + 1)) - tick * most; }

private:
    std::uint32_t state_;
};

// The run's own rows, one for each hour. A price above zero in `still` stands on each row of the days from 1 to 10.
Rows hours(int days, double level = 400, double still = 0, std::uint32_t market = 7) {
    Rows out;
    Draw draw(market);
    double price = level;
    for (int number = 0; number < days; ++number)
        for (int at = 9; at < 16; ++at) {
            Bar row{price, price, price, price, 100, first_monday + date_of(number) * day + at * hour};
            for (double* const now : {&row.high, &row.low, &row.close}) {
                price += draw.ticks(8);
                *now = price;
            }
            const auto [low, high] = std::minmax({row.open, row.high, row.low, row.close});
            row.high = high;
            row.low = low;
            if (still > 0 && number >= 1 && number <= 10) row.open = row.high = row.low = row.close = price = still;
            out.push_back(row);
        }
    return out;
}

// The periods of `length` days that the rows make, each with the midnight of its first date.
Rows periods(const Rows& rows, int length = 1) {
    Rows out;
    int now = -1;
    for (const auto& row : rows) {
        const auto date = static_cast<int>((row.timestamp - first_monday) / day);
        const int number = number_of(date) / length;
        if (number != now) {
            now = number;
            out.push_back(row);
            out.back().timestamp = first_monday + date_of(number * length) * day;
            continue;
        }
        auto& bar = out.back();
        bar.high = std::max(bar.high, row.high);
        bar.low = std::min(bar.low, row.low);
        bar.close = row.close;
    }
    return out;
}

Answer ask(const Rows& file, const Rows& rows) {
    const auto named = [&](std::size_t at, int steps) -> std::optional<internal::PeriodSpan> {
        auto date = static_cast<int>((file[at].timestamp - first_monday) / day);
        if (!steps && !trades(date)) return std::nullopt;
        const int way = steps < 0 ? -1 : 1;
        for (; steps; steps -= way) {
            date += way;
            while (date > 0 && !trades(date)) date += way;
        }
        if (date < 0) return std::nullopt;
        const auto midnight = first_monday + date * day;
        return internal::PeriodSpan{midnight + 9 * hour, midnight + 16 * hour};
    };
    return internal::period_by_prices(file.data(), file.size(), rows.data(), rows.size(), named);
}

bool ok = true;

std::string text(Answer answer) { return answer ? std::to_string(*answer) : "nothing"; }

void check(const std::string& name, Answer got, Answer right) {
    if (got == right) return;
    ok = false;
    std::cerr << "FAIL " << name << ": expected " << text(right) << ", got " << text(got) << '\n';
}

// How a file can date its days, and which period each row then holds.
struct Dating {
    const char* name;
    int right;
    int (*date)(int number);
};
constexpr int friday_for_monday(int number) { return number ? date_of(number - 1) : -3; }
constexpr Dating datings[]{
    {"its own date", 0, date_of},
    {"the evening before, Sunday for Monday", 1, [](int number) { return date_of(number) - 1; }},
    {"the evening of the last trading day, Friday for Monday", 1, friday_for_monday},
    {"the date behind, Saturday for Friday", -1, [](int number) { return date_of(number) + 1; }},
};

Rows dated(Rows file, const Dating& dating) {
    for (std::size_t at = 0; at < file.size(); ++at)
        file[at].timestamp = first_monday + dating.date(static_cast<int>(at)) * day;
    return file;
}

template <typename Change>
Rows changed(Rows file, Change change) {
    for (std::size_t at = 0; at < file.size(); ++at)
        for (double* const price : {&file[at].open, &file[at].high, &file[at].low, &file[at].close})
            *price = change(*price, static_cast<int>(at));
    return file;
}

Rows closes_alone(Rows file) {
    for (auto& row : file) row.open = row.high = row.low = row.close;
    return file;
}

Rows without_day(Rows rows, int number) {
    const auto goes = [&](const Bar& row) { return (row.timestamp - first_monday) / day == date_of(number); };
    rows.erase(std::remove_if(rows.begin(), rows.end(), goes), rows.end());
    return rows;
}

Rows part(const Rows& rows, std::size_t from, std::size_t count) {
    const auto begin = rows.begin() + static_cast<std::ptrdiff_t>(from);
    return Rows(begin, begin + static_cast<std::ptrdiff_t>(count));
}
}  // namespace

int main() {
    const auto rows = hours(60);
    const auto days = periods(rows);
    for (const auto& dating : datings) {
        const std::string name = dating.name;
        const Answer right = dating.right;
        const auto file = dated(days, dating);
        check(name, ask(file, rows), right);

        // Another source.
        const auto factor = changed(file, [](double price, int) { return price * 1.013; });
        check(name + ", another factor", ask(factor, rows), right);
        const auto more = changed(file, [](double price, int) { return price + 9.25; });
        check(name + ", some dollars beside", ask(more, rows), right);
        Draw draw(11);
        const auto shaken = changed(file, [&](double price, int) { return price * 1.013 + 9.25 + draw.ticks(3); });
        check(name + ", all prices a little beside", ask(shaken, rows), right);

        // A dividend or a split that one source has taken out and the other one hasn't, inside each of the two looks.
        for (const int until : {6, 16, 20})
            for (const double by : {1.007, 2.0, 0.1}) {
                const auto apart = changed(file, [&](double price, int at) { return at < until ? price * by : price; });
                check(name + ", another factor up to day " + std::to_string(until), ask(apart, rows), right);
            }

        // At and under zero.
        const auto under = hours(60, 3);
        check(name + ", prices around zero", ask(dated(periods(under), dating), under), right);

        // Days that stand still say nothing. Ten of them leave it to the others, or there is no answer.
        const auto quiet = hours(60, 400, 400);
        const auto beside_quiet = ask(dated(periods(quiet), dating), quiet);
        check(name + ", ten days without a move", beside_quiet ? beside_quiet : right, right);
        check(name + ", closes alone", ask(closes_alone(file), rows), {});

        // Two days off that nobody has named: the calendar has them, the market has no rows there, nor has the file.
        const auto open_rows = without_day(without_day(rows, 12), 7);
        auto open_file = file;
        open_file.erase(open_file.begin() + 12);
        open_file.erase(open_file.begin() + 7);
        check(name + ", two days off that nobody has named", ask(open_file, open_rows), right);

        // One answer for the file: each part of it says the same or nothing, and so it is beside a part of the rows.
        int silent = 0, asked = 0;
        for (std::size_t from = 0; from < file.size(); ++from) {
            const auto where = " from day " + std::to_string(from);
            for (std::size_t count = 5; from + count <= file.size(); count += 7) {
                const auto got = ask(part(file, from, count), rows);
                ++asked;
                if (got) check(name + ", a part of the file" + where, got, right);
                else ++silent;
            }
            if (const auto got = ask(file, part(rows, from * 7, rows.size() - from * 7)))
                check(name + ", a run" + where, got, right);
        }
        if (silent * 2 > asked) check(name + ", most parts of the file speak", silent, 0);
    }

    // A row counts if the run has the period that its date names, the one in front and the one behind, each one whole.
    // Ten such rows are the fewest.
    check("thirteen days, the last one not over", ask(part(days, 0, 13), part(rows, 0, 13 * 7)), 0);
    check("twelve days, the last one not over", ask(part(days, 0, 12), part(rows, 0, 12 * 7)), {});
    check("no rows", ask(days, {}), {});
    check("no file", ask({}, rows), {});

    // Where none of the three is right, there is no answer: the file of another symbol, rows that lie two days beside.
    const auto other = periods(hours(60, 400, 0, 1'234'567));
    auto two_beside = days;
    for (std::size_t at = 0; at + 2 < days.size(); ++at) {
        two_beside[at] = days[at + 2];
        two_beside[at].timestamp = days[at].timestamp;
    }
    for (std::size_t from = 0; from + 24 <= days.size(); ++from) {
        const auto where = ", from day " + std::to_string(from);
        check("the days of another symbol" + where, ask(part(other, from, 24), rows), {});
        if (from + 26 <= days.size()) check("two days beside" + where, ask(part(two_beside, from, 24), rows), {});
    }

    // The first ten rows by their own dates, the others by the evening before.
    auto torn = days;
    for (std::size_t at = 11; at < torn.size(); ++at) torn[at].timestamp -= day;
    check("two looks that don't agree", ask(torn, rows), {});

    // Weeks dated by the Sunday behind them, which names the next one.
    const auto long_rows = hours(200);
    auto weeks = periods(long_rows, 5);
    for (auto& row : weeks) row.timestamp += 6 * day;
    const auto next_week = [&](std::size_t at, int steps) -> std::optional<internal::PeriodSpan> {
        const auto monday = weeks[at].timestamp + day + steps * 7 * day;
        return internal::PeriodSpan{monday + 9 * hour, monday + 4 * day + 16 * hour};
    };
    const auto got =
        internal::period_by_prices(weeks.data(), weeks.size(), long_rows.data(), long_rows.size(), next_week);
    check("weeks by the Sunday behind", got, -1);
    return ok ? 0 : 1;
}
