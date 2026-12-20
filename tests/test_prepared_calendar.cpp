#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/runtime_ambient.hpp"
#include "../src/source/pine_host_reads.hpp"
#include "../src/timezone.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace pineforge::source {
namespace {
constexpr std::int64_t start = 1'704'067'200'000;
constexpr std::int64_t minute = 60'000;

Bar price(int i) {
    const double p = 100 + i % 23;
    return {p, p + 1, p - 1, p, 1, start + i * minute};
}

using Cap = compat::pine::IntradayCap;
using Scope = tz_util::ZoneRestoreScope;

// Keep the count test runnable against the earlier library as well.
template<class T>
auto reads(int) -> decltype(T::calendar_lookups_for_test) {
    return T::calendar_lookups_for_test;
}
template<class T>
std::uint64_t reads(long) {
    throw std::runtime_error("NOT COMPARED calendar counter absent/required");
}

template<class T, class = void>
struct DayLookup {
    std::int64_t get(std::int64_t ms, const std::string& session, const std::string& zone) {
        return T::session_day_key(ms, session, zone);
    }
    bool holds(std::int64_t) const { return false; }
};
template<class T>
struct DayLookup<T, std::void_t<typename T::DayCursor>> {
    typename T::DayCursor day;
    std::int64_t get(std::int64_t ms, const std::string& session, const std::string& zone) {
        return T::session_day_key(ms, session, zone, &day);
    }
    bool holds(std::int64_t ms) const { return day.from <= ms && ms < day.until; }
};

struct Host final : PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "20", input_tf_, false, false);
        register_security_eval(1, "40", input_tf_, false, false);
    }
    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp != price(seen).timestamp) throw std::runtime_error("chart order");
        if (batch_length) {
            const bool first = seen % 1440 == 0;
            const bool last = (seen + 1) % 1440 == 0 || seen + 1 == batch_length;
            if (!session_ismarket_ || session_isfirstbar_ != first || session_islastbar_ != last
                || session_isfirstbar_regular_ != first || session_islastbar_regular_ != last
                || chart_time_close() != bar.timestamp + minute)
                throw std::runtime_error("session edge or chart end at " + std::to_string(seen));
        }
        ++seen;
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id < 0 || id > 1) throw std::runtime_error("unknown site");
        if (bar.close != price(++sent[id] * (id ? 40 : 20) - 1).close)
            throw std::runtime_error("wrong last price");
    }
    int seen = 0, sent[2]{}, batch_length = 0;
};

// The kernel steps these two requests itself and names no caller for their
// deliveries. An explicit projection keeps them in the source host, where
// every delivery gets its own id.
void count_callers(bool source_host) {
    constexpr int bars = 4000;
    std::vector<Bar> prices;
    for (int i = 0; i < bars; ++i) prices.push_back(price(i));
    Host host;
    host.batch_length = bars;
    if (source_host) host.set_syminfo_metadata("historical_security_lookahead_projection", 1.0);
    const auto before = detail::request_caller_insertions_for_test;
    const auto lookups = detail::request_caller_lookups_for_test;
    const auto attempts = detail::static_caller_appends_for_test;
    host.run(prices.data(), bars, "1", "1");
    if (!host.last_error().empty() || host.seen != bars ||
        host.sent[0] != bars / 20 || host.sent[1] != bars / 40) {
        std::cerr << "NOT COMPARED bars=" << host.seen << '/' << bars
                  << " deliveries=" << host.sent[0] << '/' << bars / 20 << ','
                  << host.sent[1] << '/' << bars / 40 << " error=" << host.last_error() << "/empty\n";
        throw std::runtime_error("incomplete input");
    }
    const auto rows = detail::request_caller_insertions_for_test - before;
    const auto searches = detail::request_caller_lookups_for_test - lookups;
    const auto appends = detail::static_caller_appends_for_test - attempts;
    // A delivery takes an id and so ends a stretch of chart bars. Without
    // one, all the bars are a single stretch.
    const std::uint64_t deliveries = source_host ? bars / 20 + bars / 40 : 0;
    const std::uint64_t stretches = source_host ? bars / 20 : 1;
    const std::uint64_t allowed_searches = source_host ? 4 : 0;
    std::cout << (source_host ? "source host" : "kernel") << " bars=" << bars << " inserts=" << rows
              << " searches=" << searches << " append attempts=" << appends << std::endl;
    if (appends != deliveries || !rows || rows > stretches + deliveries || searches > allowed_searches)
        throw std::runtime_error("caller work grew between period ends");
}

// Measure the two feed holders in isolation from the chart driver.
void count_calendar() {
    constexpr int bars = 4000;
    TimeframeAggregator a("20", "1", "UTC", "24x7"), b("40", "1", "UTC", "24x7");
    for (int run = 0; run != 2; ++run) {
        const Scope scope;
        const auto initial = reads<Scope>(0);
        const auto feed = [&](int i) {
            for (auto* request : {&a, &b}) {
                const auto n = request == &a ? 20 : 40;
                const auto result = request->feed(price(i), std::nullopt, std::nullopt,
                                                  NativeCloseConfirmation{true});
                if (result.bar.timestamp != price(i - i % n).timestamp ||
                    result.is_complete != ((i + 1) % n == 0))
                    throw std::runtime_error("request open or end");
            }
        };
        feed(run * bars);
        const auto bound = reads<Scope>(0);
        for (int i = 1; i < bars; ++i) feed(run * bars + i);
        const auto after = reads<Scope>(0);
        std::cout << "calendar run=" << run << " setup=" << bound - initial
                  << " later=" << after - bound << "/0\n";
        if (bound - initial != 2 || after != bound)
            throw std::runtime_error("expected one binding per clock and none between bars");
    }
}

bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high &&
        a.low == b.low && a.close == b.close && a.volume == b.volume;
}

void compare(const AggregatedBar& actual, const AggregatedBar& direct) {
    if (actual.is_complete != direct.is_complete || actual.sub_bar_count != direct.sub_bar_count
        || actual.current_reached_end != direct.current_reached_end || !same(actual.bar, direct.bar)
        || bool(actual.earlier_completion) != bool(direct.earlier_completion)
        || (actual.earlier_completion &&
            (actual.earlier_completion->sub_bar_count != direct.earlier_completion->sub_bar_count ||
             !same(actual.earlier_completion->bar, direct.earlier_completion->bar)))) {
        std::cerr << "FAIL open=" << actual.bar.timestamp << '/' << direct.bar.timestamp
                  << " count=" << actual.sub_bar_count << '/' << direct.sub_bar_count
                  << " end=" << actual.is_complete << '/' << direct.is_complete << '\n';
        throw std::runtime_error("changed aggregate");
    }
}

std::vector<Bar> times() {
    std::uint32_t random = 19937;
    std::vector<Bar> result;
    for (const auto center : {1741503600000LL, 1762063200000LL}) {
        auto t = center - 39 * 60 * minute;
        for (int i = 0; i < 720; ++i) {
            random = random * 1664525u + 1013904223u;
            if (i % 53 == 0) t -= 61 * minute;
            else if (i % 31 != 0) t += (1 + (random >> 24) % 16) * minute;
            if (i == 600) t += 4 * kMsPerDay;
            auto bar = price(i);
            bar.timestamp = t;
            result.push_back(bar);
        }
    }
    return result;
}

void calendars() {
    const auto tape = times();
    struct Clock {
        std::string zone, hours, target;
        struct Answer {
            AggregatedBar result;
            std::int64_t day, open, label;
        };
        std::vector<Answer> answers;
        TimeframeAggregator feed;
        DayLookup<Cap> days;
        Clock(std::string z, std::string h, std::string tf)
            : zone(z), hours(h), target(tf), feed(target, "1", zone, hours) {}
        AggregatedBar push(TimeframeAggregator& request, const Bar& bar) const {
            return request.feed(bar, std::nullopt, bar.timestamp + minute, "1", target,
                                NativeCloseConfirmation{true});
        }
    };
    Clock clocks[]{
        {"America/New_York", "24x7", "60"},
        {"Europe/Berlin", "0830-1600:23456", "D"},
        {"America/New_York", "0900-1130,1300-1600:23456", "90"},
        {"America/New_York", "1800-1700:23456", "W"},
        {"UTC", "0900-1600#20250310/0900-1230#20250311/0900-1600", "D"},
        {"America/New_York", "2200-0200", "120"}
    };
    // Outside the run each query takes the ordinary lookup path.
    for (auto& c : clocks) {
        if (!native_calendar::parse_session(c.hours, c.zone))
            throw std::runtime_error("NOT COMPARED session invalid/valid: " + c.hours);
        auto direct = c.feed;
        for (const auto& bar : tape) {
            const auto t = bar.timestamp;
            c.answers.push_back({c.push(direct, bar), Cap::session_day_key(t, c.hours, c.zone),
                                 direct.bucket_open_ms(t), direct.bar_label_ms(t)});
        }
    }
    const auto step = [&](std::size_t i) {
        for (auto& c : clocks) {
            const auto& expected = c.answers.at(i);
            const auto t = tape[i].timestamp;
            compare(c.push(c.feed, tape[i]), expected.result);
            if (c.days.get(t, c.hours, c.zone) != expected.day
                || c.feed.bucket_open_ms(t) != expected.open || c.feed.bar_label_ms(t) != expected.label)
                throw std::runtime_error("day or label at " + std::to_string(t) + " in " + c.hours);
        }
    };
    // Save a developing period, advance past it, then restore into
    // another run on this thread. Alternate the clocks on each input.
    constexpr std::size_t mid = 123;
    std::vector<TimeframeAggregator> saved;
    {
        const Scope run;
        for (std::size_t i = 0; i < mid; ++i) step(i);
        for (const auto& c : clocks) saved.push_back(c.feed);
        for (std::size_t i = mid; i < mid + 100; ++i) step(i);
    }
    {
        const Scope run;
        for (std::size_t i = 0; i < saved.size(); ++i) clocks[i].feed = saved[i];
        for (std::size_t i = mid; i < tape.size(); ++i) step(i);
    }
}

// 17:30 lies between the usual start of this session's day (17:00) and its
// first trade (18:00). The declared start decides which day holds it, so a day
// kept under one start must not answer under another.
void day_start() {
    const std::string zone = "America/New_York", hours = "1800-1700";
    constexpr std::int64_t t = 1'748'986'200'000;  // Tuesday 2025-06-03 17:30
    const Scope run;
    DayLookup<Cap> days;
    const auto ask = [&] {
        const auto key = days.get(t, hours, zone);
        const auto fresh = Cap::session_day_key(t, hours, zone);
        if (key != fresh)
            throw std::runtime_error("kept day " + std::to_string(key) + '/' + std::to_string(fresh));
        if (!days.holds(t)) throw std::runtime_error("NOT COMPARED no day kept");
        return key;
    };
    const auto usual = ask();
    {
        const ::pineforge::internal::DayRollScope declared(0.0);  // The day starts at the first trade.
        if (ask() == usual) throw std::runtime_error("NOT COMPARED the declared start moves no day");
    }
    if (ask() != usual) throw std::runtime_error("the usual start did not return");
}

void continue_live() {
    std::vector<Bar> bars;
    for (int i = 0; i < 160; ++i) bars.push_back(price(i));
    Host batch, live;
    batch.run(bars.data(), 160, "1", "1");
    if (batch.seen != 160 || !batch.last_error().empty())
        throw std::runtime_error("NOT COMPARED batch=" + std::to_string(batch.seen) + "/160");
    if (!live.stream_begin(bars.data(), 53, "1", "1"))
        throw std::runtime_error("NOT COMPARED warmup failed/accepted: " + live.last_error());
    for (int i = 53; i < 160; ++i) {
        if (!live.stream_push_bar(bars[i]))
            throw std::runtime_error("live input " + std::to_string(i) + ": " + live.last_error());
    }
    if (!live.stream_end(true) || live.seen != batch.seen ||
        live.sent[0] != batch.sent[0] || live.sent[1] != batch.sent[1])
        throw std::runtime_error("live delivery: " + live.last_error());
}
} // namespace

struct ReportSinkEquityTestAccess {
    using Key = PineStrategyHost::RequestCallerKey;
    using Dictionary = std::map<Key, std::uint64_t>;

    static void fold(BrokerStateHashSink& sink, const Key& key, std::uint64_t caller) {
        sink.i(key.kind);
        sink.i(key.first);
        sink.i(key.second);
        sink.i(key.third);
        sink.u(key.occurrence);
        sink.s(key.text);
        sink.u(caller);
    }

    static void compare_ids(Host& host, Host& ordinary, const Dictionary& expected) {
        const auto& ids = host.request_caller_ids_;
        if (ids.size() != expected.size() || host.request_next_caller_ != expected.size() + 1) {
            std::cerr << "NOT COMPARED keys=" << ids.size() << '/' << expected.size()
                      << " next=" << host.request_next_caller_ << '/' << expected.size() + 1 << '\n';
            throw std::runtime_error("caller population");
        }
        BrokerStateHashSink ordered, observed;
        ordered.u(expected.size());
        observed.u(ids.size());
        for (const auto& entry : expected) {
            if (ids.find(entry.first) != entry.second) throw std::runtime_error("lost key");
            fold(ordered, entry.first, entry.second);
        }
        auto it = expected.begin();
        ids.for_each([&](Key key, std::int64_t second, std::uint64_t id) {
            key.second = second;
            if (it == expected.end() || key < it->first || it->first < key || id != it->second)
                throw std::runtime_error("caller order");
            fold(observed, key, id);
            ++it;
        });
        if (it != expected.end() || observed.h != ordered.h)
            throw std::runtime_error("ordered caller hash");
        BrokerStateHashSink a, b;
        host.hash_host_extension(a);
        ordinary.hash_host_extension(b);
        if (a.h != b.h) throw std::runtime_error("chart history hash");
    }

    static void callers() {
        Host host, ordinary;
        CacheDefaults::NativeWindows windows;
        windows.caller_window_runs = 17;
        for (auto* owner : {&host, &ordinary}) {
            CacheDefaults{}.apply_native(*owner, windows);
            owner->pine_security_states_.try_emplace(0);
            owner->reset_request_delivery_state();
        }
        Dictionary expected;
        const auto id = [&](Key key) {
            return expected.try_emplace(key, expected.size() + 1).first->second;
        };
        const auto add = [&](Key key) {
            const auto next = id(key);
            if (host.request_caller_id(key) != next || ordinary.request_caller_id(key) != next)
                throw std::runtime_error("site identity");
        };
        for (int i = 0; i < 400; ++i) {
            const auto t = start + (i + 7 * (i / 83)) * minute;
            NativeDecisionContext decision{};
            decision.coordinate.interval_index = i;
            decision.coordinate.input_interval_index = i;
            decision.script_interval.open_ms = decision.input_interval.open_ms = t;
            decision.script_interval.last_traded_close_ms = t + minute;
            const bool tick = i >= 217;
            const Key chart{2, t, i, tick ? i : t};
            const Key input{1, i, t, tick ? i : t};
            const auto chart_id = id(chart), input_id = id(input);
            // Build the other history one key at a time in encounter order.
            ordinary.record_chart_caller(chart, tick ? i : -1, i, t + minute);
            if (ordinary.request_caller_id(input) != input_id) throw std::runtime_error("input id");
            NativeInputContext bar{};
            bar.input_index = i;
            bar.input_interval = decision.input_interval;
            bar.script_interval = decision.script_interval;
            for (int revision = 0; revision < 2; ++revision) {
                const auto actual = tick ? host.request_input_caller(decision) : host.request_input_caller(bar);
                if (actual != input_id || host.request_body_caller(decision) != chart_id ||
                    ordinary.request_body_caller(decision) != chart_id)
                    throw std::runtime_error("repeated chart or input id");
            }
            if (i % 5 == 4) add({5, 2, i / 5, 0});
            if (i % 7 == 6) add({5, 10, i / 7, 0});
            // Three slots inside each chart and a separate phase at the same slot.
            for (int child = 0; child < 3; ++child) add({5, 1, 3 * i + child, 0});
            if (i % 19 == 0) add({5, 1, 3 * i + 1, 1});
            if (i == 0 || i == 163 || i == 217) compare_ids(host, ordinary, expected);
        }
        compare_ids(host, ordinary, expected);
        add({1, 5, start + 5 * minute - 1, start + 5 * minute});
        add({2, start + 7 * minute, 7, -1});
        add({5, 0, 3, 0, 1, "later"});
        NativeDecisionContext earlier{};
        earlier.script_interval.open_ms = start + 7 * minute;
        earlier.script_interval.last_traded_close_ms = start + 9 * minute;
        earlier.coordinate.input_interval_index = 9;
        earlier.coordinate.interval_index = 7;
        const auto prior = id({2, start + 7 * minute, 7, start + 7 * minute});
        if (host.request_body_caller(earlier) != prior || ordinary.request_body_caller(earlier) != prior)
            throw std::runtime_error("earlier chart id");
        for (int i : {2, 14, 3, 14}) {
            const auto t = start + i * minute + 1;
            earlier.script_interval.open_ms = t;
            earlier.script_interval.last_traded_close_ms = t + minute;
            const auto inserted = id({2, t, 7, 9});
            if (host.request_body_caller(earlier) != inserted ||
                ordinary.request_body_caller(earlier) != inserted ||
                host.request_chart_caller_for(start + 7 * minute) != prior)
                throw std::runtime_error("late insert or revised neighbour");
        }
        compare_ids(host, ordinary, expected);
    }

    // Bytes of the mapping at this address which this process holds now.
    static std::size_t held(const void* data) {
        std::size_t kilobytes = 0;
#if defined(__linux__)
        std::ifstream maps("/proc/self/smaps");
        const auto at = reinterpret_cast<std::uintptr_t>(data);
        bool here = false, found = false;
        for (std::string line; !found && std::getline(maps, line);) {
            std::uintptr_t first = 0, past = 0;
            char dash = 0;
            std::istringstream range(line);
            if (range >> std::hex >> first >> dash >> past && dash == '-') here = first <= at && at < past;
            else if (here && line.rfind("Rss:", 0) == 0) {
                std::istringstream(line.substr(4)) >> kilobytes;
                found = true;
            }
        }
        if (!found) throw std::runtime_error("NOT COMPARED mapping absent/present");
#else
        (void)data;
#endif
        return kilobytes * 1024;
    }

    // The caller window bounds both tables of the shared history: up to the
    // window they stay in memory and open no file, above it their pages are
    // released once per window of new rows.
    static void memory_window() {
        constexpr std::size_t window = 17, changes = 60 * window;
        int failures = 0;
        const auto check = [&](bool ok, const char* what, std::size_t rows, std::size_t bytes) {
            if (ok) return;
            if (++failures <= 12)
                std::cerr << "FAIL " << what << " rows=" << rows << " bytes=" << bytes << '\n';
        };
        const auto prepare = [&](Host& host) {
            CacheDefaults::NativeWindows windows;
            windows.caller_window_runs = window;
            CacheDefaults{}.apply_native(host, windows);
            host.pine_security_states_.try_emplace(0);
            host.reset_request_delivery_state();
        };
        const auto input = [](Host& host, int index, std::int64_t input_ms, std::int64_t open, std::int64_t end) {
            NativeInputContext bar{};
            bar.input_index = index;
            bar.input_interval.open_ms = input_ms;
            bar.script_interval.open_ms = open;
            bar.script_interval.last_traded_close_ms = end;
            return host.request_input_caller(bar);
        };

        // Daily charts from hourly prices with holes: few days continue the
        // stretch before them, so the stretches grow with the days.
        constexpr std::int64_t hour = 60 * minute, day = 24 * hour;
        Host daily;
        prepare(daily);
        std::uint32_t random = 4711;
        std::vector<std::uint64_t> chart_ids, input_ids;
        std::vector<int> firsts;
        std::size_t checked = 0, memory_rows = 0, used = 0;
        int index = 0;
        for (std::int64_t d = 0; checked < 60; ++d) {
            if (d > 100'000) throw std::runtime_error("NOT COMPARED too few stretches");
            random = random * 1664525u + 1013904223u;
            const auto open = start + d * day;
            const int hours = 1 + (random >> 24) % 23;
            firsts.push_back(index);
            for (int h = 0; h < hours; ++h, ++index) {
                const auto id = input(daily, index, open + h * hour, open, open + (h + 1) * hour);
                if (h) continue;
                input_ids.push_back(id);
                chart_ids.push_back(id - 1);
                const auto& bars = daily.request_caller_ids_.bars();
                if (!bars) throw std::runtime_error("NOT COMPARED shared history absent/present");
                const auto& runs = bars->runs;
                if (!runs.size()) continue;
                if (runs.size() <= window) {
                    check(runs.resident_bytes(), "a stretch table inside the window opened a file", bars->used, 0);
                    memory_rows = runs.size();
                } else {
                    check(!runs.resident_bytes(), "a stretch table above the window is in memory",
                          bars->used, runs.resident_bytes());
                    if (!runs.resident_bytes() && bars->used != used && bars->used % window == 0) {
                        const auto kept = held(runs.data());
                        check(!kept, "stretch pages kept after a window", bars->used, kept);
                        ++checked;
                    }
                }
                used = bars->used;
            }
        }
        if (!memory_rows) throw std::runtime_error("NOT COMPARED no table inside the window");
        for (std::size_t d = 0; d < chart_ids.size(); ++d) {
            const auto open = start + static_cast<std::int64_t>(d) * day;
            if (daily.request_chart_caller_for(open) != chart_ids[d]
                || daily.request_caller_ids_.find({1, firsts[d], open, open}) != input_ids[d])
                throw std::runtime_error("daily id after release at " + std::to_string(d));
        }

        // Late opens in front of the newest chart are edits of the history.
        Host late;
        prepare(late);
        for (int i = 0; i < static_cast<int>(changes) + 2; ++i) {
            const auto t = start + i * minute;
            input(late, i, t, t, t + minute);
        }
        std::vector<std::uint64_t> ids;
        const auto& prefix = late.request_chart_prefix_;
        for (std::size_t i = 0; i < changes; ++i) {
            const auto t = start + static_cast<std::int64_t>(i) * minute + 1;
            const bool last_of_window = (i + 1) % window == 0;
            if (last_of_window) {
                // The run's own step without its final write to the row, so
                // that the pages counted below are the table's alone.
                const auto position = late.chart_caller_position(t);
                const auto id = late.request_caller_id({2, t, 7, 9});
                late.request_chart_prefix_.edit(late, position, {t, id, 7, 9, t + minute}, false);
                ids.push_back(id);
            } else {
                NativeDecisionContext decision{};
                decision.script_interval.open_ms = t;
                decision.script_interval.last_traded_close_ms = t + minute;
                decision.coordinate.interval_index = 7;
                decision.coordinate.input_interval_index = 9;
                ids.push_back(late.request_body_caller(decision));
            }
            if (prefix.changed != i + 1) throw std::runtime_error("NOT COMPARED edits");
            if (prefix.edits.size() <= window) {
                check(prefix.edits.resident_bytes(), "an edit table inside the window opened a file", i + 1, 0);
            } else {
                check(!prefix.edits.resident_bytes(), "an edit table above the window is in memory",
                      i + 1, prefix.edits.resident_bytes());
                if (!prefix.edits.resident_bytes() && last_of_window) {
                    const auto kept = held(prefix.edits.data());
                    check(!kept, "edit pages kept after a window", i + 1, kept);
                }
            }
        }
        for (std::size_t i = 0; i < changes; ++i) {
            if (late.request_chart_caller_for(start + static_cast<std::int64_t>(i) * minute + 1) != ids[i])
                throw std::runtime_error("late id after release at " + std::to_string(i));
        }
        std::cout << "window=" << window << " stretches=" << daily.request_caller_ids_.bars()->used
                  << " edits=" << prefix.changed << " failures=" << failures << std::endl;
        if (failures) throw std::runtime_error("the history ignores the caller window");
    }
};
} // namespace pineforge::source

int main() {
    using namespace pineforge::source;
    int failed = 0;
    const auto part = [&](const char* name, auto run) {
        try {
            run();
            std::cout << "PASS " << name << std::endl;
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "FAIL " << name << ": " << error.what() << std::endl;
        }
    };
    part("callers of kernel requests", [] { count_callers(false); });
    part("callers of source host requests", [] { count_callers(true); });
    part("calendar lookups", count_calendar);
    part("caller ids", ReportSinkEquityTestAccess::callers);
    part("memory window", ReportSinkEquityTestAccess::memory_window);
    part("calendars", calendars);
    part("declared day start", day_start);
    part("live", continue_live);
    return failed != 0;
}
