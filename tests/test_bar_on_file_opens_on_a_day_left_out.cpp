#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// An exchange can hold a short session on a holiday and count it for the next day. Then its own bar of that day opens
// with the holiday's session, a Tuesday's on the Sunday evening. The list of all trading days can leave the holiday
// out and open the next day at its usual time. Such a bar "lasts up to its last price" all the same, and the run's
// bars show it (docs/pages/mtf.md). So without lookahead a request for days shows it with the chart bar that holds its
// last row, and with lookahead from its first row on. Before, the holiday's session made a day of its own. With the
// next opening the request showed the close that the exchange's day had only at its end.
//
// In a file with other volumes the highs and the lows tell it, and "in doubt" the bar "waits for the day behind it"
// (the same page). If the file has a bar for the holiday alone, and none for the next day, "its volume or its prices
// show that it has no more", and it ends with the holiday.
//
// It is so for a request in the script's text, also for one that has no other beside it, and for one that the script
// makes while it runs. The dates and the prices are made up: each row trades at its number, from 1 on, and the bars on
// file close at a price of their own, a quarter of a point above the last row.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_date = 21550;  // Monday, 1 January 2029, in days since 1970
constexpr int holidays[]{14, 39};    // a Monday and a Friday, in days behind it
constexpr int last_day = 53;         // a Friday, not compared: nothing tells whether its bar goes on behind the data
constexpr int short_close = 720;     // of a holiday's session, in minutes from midnight
constexpr Stamp at(int day, int minutes) { return ((first_date + day) * 1440 + 300 + minutes) * 60'000; }

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight of the date, five hours behind UTC
};
constexpr Market markets[]{{"1700-1700", -420, 1020}, {"1700-1600", -420, 960}, {"0900-1500", 540, 900}};

// How the bars on file stand to the rows, which have a volume of 1 each and a high half a point above their price.
struct File {
    const char* name;
    double volume;        // of a row on file
    double high = 0;      // how far its highs lie above those of the rows
    bool alike = false;   // all rows and bars have one high and one low
    bool parted = false;  // it has a bar for each holiday alone, and none for the day behind it
};
constexpr File files[]{{"the rows' volumes", 1},
                       {"other volumes", 1.3},
                       {"other volumes, one high", 1.3, 0, true},
                       {"other volumes, other highs", 1.3, 0.25},
                       {"bars for the holidays alone", 1, 0, true, true}};

enum class Way {
    written,  // the requests stand in the script's text
    alone,    // so does the one without lookahead, and there is no other
    made      // the script makes them while it runs
};
constexpr const char* way_names[]{"in the script's text", "alone in the script's text", "made while it runs"};

struct Look {
    int first, last;              // the rows of the chart bar
    std::array<double, 2> shown;  // without lookahead and with it
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    Script(const Market& market, Way way) : way_(way) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        if (way != Way::alone) runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double price = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) price = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (way_ == Way::made) return;
        register_security_eval(0, "D", input_tf_, false, false);
        if (way_ == Way::written) register_security_eval(1, "D", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t ahead = 0; way_ == Way::made && ahead < 2; ++ahead) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({ahead, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("D", ahead != 0, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            known_[ahead] = dynamic_cast<const Made&>(service.published(handle)).price;
        }
        looks.push_back({static_cast<int>(bar.open), static_cast<int>(bar.close), known_});
    }

    const Way way_;
    std::array<double, 2> known_{};
};

constexpr double open_question = -1;  // what a request shows for a day that the file lacks isn't compared
struct Data {
    std::vector<Bar> rows, bars;
    std::vector<std::pair<Stamp, Stamp>> list;
    // By row: what a request shows without lookahead on a chart bar that ends with it, and with lookahead on one that
    // begins with it.
    std::vector<std::array<double, 2>> right;

    Data(const Market& market, const File& file) {
        double over = 0;  // the close of the last bar on file that is over
        bool holiday = false;
        std::size_t begins = 0;
        for (int day = 0; day <= last_day; ++day) {
            if (day % 7 > 4) continue;
            const bool behind_holiday = std::exchange(
                holiday, std::find(std::begin(holidays), std::end(holidays), day) != std::end(holidays));
            if (!behind_holiday || file.parted) begins = rows.size();
            const int closes = holiday ? short_close : market.closes;
            for (int minutes = market.opens; minutes < closes; minutes += 60) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, file.alike ? 1000 : price + 0.5, file.alike ? 0.5 : price - 0.5, price, 1,
                                at(day, minutes)});
            }
            if (!holiday) list.emplace_back(at(day, market.opens), at(day, market.closes));
            if (holiday && !file.parted) continue;  // its rows are of the next day's bar
            const bool lacks = behind_holiday && file.parted;
            const Bar &begin = rows[begins], &end = rows.back();
            const double close = end.close + 0.25;
            if (!lacks)
                bars.push_back({begin.open, end.high + file.high, begin.low, close,
                                static_cast<double>(rows.size() - begins) * file.volume, begin.timestamp});
            right.resize(rows.size(), {over, lacks ? open_question : close});
            over = lacks ? open_question : close;
            // A holiday's session ends ahead of the usual close, and the next chart bar shows that it is over.
            if (!holiday) right.back()[0] = over;
        }
        right.resize(begins);  // the last bar on file and the data end together
    }
};

bool shows_it_with_its_last_price(const Market& market, const File& file, Way way, const char* chart) {
    const auto name = std::string("[") + market.hours + "; " + file.name + "; chart " + chart + "; "
        + way_names[static_cast<int>(way)] + "] ";
    const Data data(market, file);
    Script script(market, way);
    if (script.set_symbol_calendar(data.list)
        && script.set_native_security_feed("D", data.bars.data(), static_cast<int>(data.bars.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", chart);
    if (!script.last_error().empty() || script.looks.size() < 30) {
        std::cerr << "NOT COMPARED " << name << "expected chart bars without an error, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const std::size_t asked = way == Way::alone ? 1 : 2;
    for (std::size_t ahead = 0; ahead < asked; ++ahead) {
        std::size_t wrong = 0, compared = 0;
        for (const Look& look : script.looks) {
            const auto row = static_cast<std::size_t>(ahead ? look.first : look.last) - 1;
            const double want = row < data.right.size() ? data.right[row][ahead] : open_question;
            if (want == open_question) continue;
            ++compared;
            if (look.shown[ahead] == want || wrong++) continue;
            std::cerr << "FAIL " << name << (ahead ? "with" : "without") << " lookahead, on the chart bar of rows "
                      << look.first << " to " << look.last << ": expected " << want << ", got " << look.shown[ahead];
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << compared << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const File& file : files)
            for (const Way way : {Way::written, Way::alone, Way::made})
                for (const char* const chart : {"60", "240", "1D"})
                    // A chart of days ends the holiday's bar with the holiday itself.
                    if (!file.parted || chart[0] == '6') ok &= shows_it_with_its_last_price(market, file, way, chart);
    return ok ? 0 : 1;
}
