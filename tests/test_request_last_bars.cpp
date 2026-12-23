// calc_bars_count: a request reads only the last bars of its series.
//
//   [t, i] = request.security(syminfo.tickerid, "60", [time, bar_index], calc_bars_count = 4)
//
// The bar that forms on the last chart bar counts. The first bar the request reads is bar 0
// of its expression; before it a value is na and an array is empty. Requests of one symbol
// and timeframe read the same bars: as many as the largest count asks for, and all of them
// where one request gives no count.
//
// The openings and numbers in `alone` and `shared` were recorded on TradingView, on a chart
// of 15 minutes whose last bar opens on a Tuesday at 23:45, `shared` from 22:45 on. The
// prices are made up, and so are the numbers of a request that reads all bars: they depend
// on the chart's first bar. What follows behind `shared` has the same rule and no recording.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
constexpr std::int64_t monday = 20'367 * day;  // 6 October 2025, the chart's first day
constexpr int days = 16;
constexpr char other[] = "TEST:OTHER";

enum class Kind { Off, On, Gaps, Array, Chosen };  // Chosen: the script names it only during the run

// What the script reads from the chart bar of this time on (1845 is 18:45) on the last day.
// "2300/5" is the requested bar of 23:00, number 5; days and weeks go by their date. An
// array gives its first and its last element. Nothing stands for na and for an empty array.
struct Read {
    int at;
    const char* text;
};

struct Request {
    const char* timeframe;
    double count;  // 0: the script gives none
    Kind kind;
    std::vector<Read> reads;  // compared from the first one's time on
    bool foreign = false;
};

std::string named(const Bar& bar, const std::string& timeframe, std::int64_t number) {
    const auto since = bar.timestamp - monday;
    const auto clock = since % day / minute;
    const bool dated = timeframe == "1D" || timeframe == "1W";
    return std::to_string(dated ? 1006 + since / day : clock / 60 * 100 + clock % 60) + "/"
        + std::to_string(number);
}

struct Host final : source::PineStrategyHost {
    explicit Host(const std::vector<Request>& wanted)
        : requests(wanted), numbers(wanted.size(), -1), first(wanted.size()), now(wanted.size()),
          cursors(wanted.size()) {}

    const std::vector<Request>& requests;
    std::vector<std::int64_t> numbers;
    std::vector<std::string> first, now;
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> cursors;
    std::vector<std::vector<std::string>> seen;  // by chart bar, then by request

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const auto& request = requests[i];
            const std::string timeframe = request.timeframe;
            const int id = static_cast<int>(i);
            const bool on = request.kind == Kind::On, gaps = request.kind == Kind::Gaps;
            if (request.kind == Kind::Chosen) continue;
            if (request.kind == Kind::Array) {
                if (request.foreign) register_security_lower_tf_eval(id, other, timeframe, input_tf_);
                else register_security_lower_tf_eval(id, timeframe, input_tf_);
            } else if (request.foreign) {
                register_security_eval(id, other, timeframe, input_tf_, on, gaps, false);
            } else {
                register_security_eval(id, timeframe, input_tf_, on, gaps);
            }
            if (request.count > 0) limit_security_bars(id, request.count);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (requests[i].foreign) numbers[i] = pine_bar_index();
        else if (security_series_slot_is_new(id)) ++numbers[i];
        const auto text = named(bar, requests[i].timeframe, numbers[i]);
        if (requests[i].kind != Kind::Array) {
            now[i] = text;
        } else if (complete) {
            if (security_lower_tf_sub_bar_index(id) == 0) first[i] = text;
            now[i] = first[i] + " to " + text;
        }
    }
    void clear_security(int id) override { now[static_cast<std::size_t>(id)].clear(); }
    void on_source_bar(const Bar& bar) override {
        const auto at = static_cast<std::uint64_t>(seen.size());
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const auto& request = requests[i];
            auto& cursor = cursors[i];
            if (request.kind != Kind::Chosen) continue;
            if (!cursor && request.foreign) {
                cursor.emplace(make_runtime_security_cursor(std::string(other), std::string(request.timeframe),
                                                            false, false, false, false, false, request.count));
            } else if (!cursor) {
                cursor.emplace(make_runtime_security_cursor(request.timeframe, false, false, false,
                                                            false, request.count));
            }
            cursor->feed({bar, at, at + 1}, [&](const Bar& requested, bool) {
                now[i] = named(requested, request.timeframe, cursor->requested_index);
            }, [] {});
        }
        seen.push_back(now);
    }
};

// Bars of `step` minutes, `behind` of them after the chart's last bar.
std::vector<Bar> rows(int step, int behind) {
    std::vector<Bar> bars;
    for (std::int64_t at = 0; at < days * day + behind * step * minute; at += step * minute) {
        const double price = 100 + static_cast<double>(at / minute % 97);
        bars.push_back({price, price + 1, price - 1, price, 1, monday + at});
    }
    return bars;
}

bool give_other_symbol(Host& host, const char* timeframe, int step) {
    const auto bars = rows(step, 2);
    std::vector<std::int64_t> closes;
    for (const auto& bar : bars) closes.push_back(bar.timestamp + step * minute);
    return host.set_symbol_feed(other, timeframe, bars.data(), closes.data(), static_cast<int>(bars.size()));
}

// With `finer`, the run has bars of a minute and the exchange's daily bars, too. Without
// them an array of the chart's symbol has nothing to read and stays empty.
bool matches(const char* name, const std::vector<Request>& requests, bool finer) {
    Host host(requests);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    bool ready = true;
    if (std::any_of(requests.begin(), requests.end(), [](const Request& request) { return request.foreign; })) {
        ready = host.set_symbol_facts(other, "timezone", "UTC")
            && host.set_symbol_facts(other, "session", "24x7")
            && give_other_symbol(host, "60", 60) && give_other_symbol(host, "5", 5);
    }
    if (finer) {
        const auto minutes = rows(1, 2);
        const auto daily = rows(1440, 2);
        ready = ready && host.set_aux_security_feed(minutes.data(), static_cast<int>(minutes.size()), "1")
            && host.set_native_security_feed("1D", daily.data(), static_cast<int>(daily.size()));
    }
    const auto chart = rows(15, 0);
    if (ready) host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (host.seen.size() != chart.size() || !host.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu chart bars and no error, got %zu and '%s'\n",
                     name, chart.size(), host.seen.size(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto& request = requests[i];
        const bool loaded = finer || request.foreign || request.kind != Kind::Array;
        auto next = loaded ? request.reads.begin() : request.reads.end();
        const char* want = loaded ? nullptr : "";
        for (std::size_t bar = chart.size() - 96; bar < chart.size(); ++bar) {
            const int at = static_cast<int>(bar % 96 / 4 * 100 + bar % 4 * 15);
            if (next != request.reads.end() && next->at == at) want = (next++)->text;
            if (!want || host.seen[bar][i] == want) continue;
            std::fprintf(stderr, "FAIL %s%s, request %zu, %s with %g bars, at %d: expected '%s', got '%s'\n",
                         name, finer ? " with finer bars" : "", i, request.timeframe, request.count,
                         at, want, host.seen[bar][i].c_str());
            ok = false;
        }
    }
    return ok;
}

}  // namespace

int main() {
    const std::vector<Read> six_hours{{0, ""}, {1845, "1800/0"}, {1945, "1900/1"}, {2045, "2000/2"},
                                      {2145, "2100/3"}, {2245, "2200/4"}, {2345, "2300/5"}};
    const std::vector<Read> all_halves{{2315, "2300/766"}, {2345, "2330/767"}};
    const std::vector<Read> seven{{0, ""}, {2315, "2325/0 to 2325/0"}, {2330, "2330/1 to 2340/3"},
                                  {2345, "2345/4 to 2355/6"}};
    const std::vector<Read> thirty_five{{0, ""}, {2315, "2325/0 to 2329/4"}, {2330, "2330/5 to 2344/19"},
                                        {2345, "2345/20 to 2359/34"}};
    const std::vector<Request> alone{
        {"60", 4, Kind::Off, six_hours},
        {"60", 6, Kind::Off, six_hours},
        {"30", 3, Kind::Off, all_halves},
        {"30", 0, Kind::Off, all_halves},
        {"1W", 2, Kind::Off, {{0, "1013/0"}}},
        {"1W", 2, Kind::On, {{0, "1020/1"}}},
        {"5", 7, Kind::Array, seven},
        {"3", 8, Kind::Array, {{0, ""}, {2330, "2336/0 to 2342/2"}, {2345, "2345/3 to 2357/7"}}},
        {"1", 20, Kind::Array, thirty_five},
        {"1", 35, Kind::Array, thirty_five}};

    const std::vector<Read> four_hours{{0, ""}, {2045, "2000/0"}, {2145, "2100/1"}, {2245, "2200/2"},
                                       {2345, "2300/3"}};
    const std::vector<Read> nine{{0, ""}, {2315, "2315/0 to 2325/2"}, {2330, "2330/3 to 2340/5"},
                                 {2345, "2345/6 to 2355/8"}};
    std::vector<Request> shared{
        {"5", 7, Kind::Array, nine},
        {"5", 9, Kind::Array, nine},
        {"60", 4, Kind::Off, four_hours},
        {"60", 4, Kind::On, {{0, ""}, {2000, "2000/0"}, {2100, "2100/1"}, {2200, "2200/2"}, {2300, "2300/3"}}},
        {"60", 4, Kind::Gaps, {{0, ""}, {2045, "2000/0"}, {2100, ""}, {2145, "2100/1"}, {2200, ""},
                               {2245, "2200/2"}, {2300, ""}, {2345, "2300/3"}}}};

    bool ok = matches("alone", alone, false);
    ok &= matches("alone", alone, true);
    ok &= matches("shared", shared, false);
    // A value of a request shorter than the chart's bars needs finer bars.
    shared.push_back({"5", 8, Kind::Off, {{0, ""}, {2315, "2325/2"}, {2330, "2340/5"}, {2345, "2355/8"}}});
    ok &= matches("shared", shared, true);

    // The chart's own bars are those that the script runs on, whatever such a request asks for.
    ok &= matches("the chart's own bars", {
        {"15", 5, Kind::Off, {{2345, "2345/1535"}}},
        {"15", 5, Kind::Chosen, {{2345, "2345/1535"}}}}, false);

    const std::vector<Request> longer{
        {"60", 4, Kind::Chosen, four_hours},
        {"1D", 3, Kind::Off, {{0, "1020/1"}, {2345, "1021/2"}}}};
    ok &= matches("longer than the chart's bars", longer, false);
    ok &= matches("longer than the chart's bars", longer, true);
    // The first bar opens inside a chart bar. With lookahead a chart bar reads the
    // requested bar that opens with it.
    ok &= matches("inside a chart bar", {
        {"5", 8, Kind::Array, {{0, ""}, {2315, "2320/0 to 2325/1"}, {2330, "2330/2 to 2340/4"},
                               {2345, "2345/5 to 2355/7"}}},
        {"5", 8, Kind::On, {{0, ""}, {2330, "2330/2"}, {2345, "2345/5"}}}}, true);
    ok &= matches("another symbol", {
        {"60", 0, Kind::Off, {{2245, "2200/382"}, {2345, "2300/383"}}},
        {"60", 4, Kind::Off, six_hours, true},
        {"60", 6, Kind::Off, six_hours, true},
        {"5", 7, Kind::Array, seven, true}}, false);
    ok &= matches("another symbol, chosen during the run", {
        {"60", 4, Kind::Chosen, four_hours, true}}, false);
    ok &= matches("all bars of a symbol chosen during the run", {
        {"60", 0, Kind::Chosen, {{2245, "2200/382"}, {2345, "2300/383"}}, true}}, false);
    return ok ? 0 : 1;
}
