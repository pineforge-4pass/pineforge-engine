#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/source/pine_host_reads.hpp"
#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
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
};
template<class T>
struct DayLookup<T, std::void_t<typename T::DayCursor>> {
    typename T::DayCursor day;
    std::int64_t get(std::int64_t ms, const std::string& session, const std::string& zone) {
        return T::session_day_key(ms, session, zone, &day);
    }
};

struct Host final : PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(first_id, "20", input_tf_, false, false);
        register_security_eval(first_id + 1, "40", input_tf_, false, false);
    }
    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp != price(seen).timestamp) throw std::runtime_error("chart order");
        if (batch_length) {
            const bool first = seen % 1440 == 0;
            // expectation corrected: 1 -> 0, because the data stop inside the session. Recorded on TradingView:
            // a chart whose data stop inside a session has no last flag on its final bar.
            const bool last = (seen + 1) % 1440 == 0;
            if (!session_ismarket_ || session_isfirstbar_ != first || session_islastbar_ != last
                || session_isfirstbar_regular_ != first || session_islastbar_regular_ != last
                || chart_time_close() != bar.timestamp + minute)
                throw std::runtime_error("session edge or chart end at " + std::to_string(seen));
        }
        ++seen;
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        id -= first_id;
        if (id < 0 || id > 1) throw std::runtime_error("unknown site");
        if (bar.close != price(++sent[id] * (id ? 40 : 20) - 1).close)
            throw std::runtime_error("wrong last price");
    }
    int seen = 0, sent[2]{}, batch_length = 0, first_id = 0;
};

// The kernel steps these two requests itself and names no caller for their
// deliveries. It numbers its requests from 0, so a first id of 1 keeps them
// in the source host, where every delivery gets its own id.
void count_callers(bool source_host) {
    constexpr int bars = 4000;
    std::vector<Bar> prices;
    for (int i = 0; i < bars; ++i) prices.push_back(price(i));
    Host host;
    host.batch_length = bars;
    if (source_host) host.first_id = 1;
    const auto before = detail::request_caller_insertions_for_test;
    const auto lookups = detail::request_caller_lookups_for_test;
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
    // One row for the input, and one for each request whose deliveries take a number.
    const std::uint64_t places = source_host ? 3 : 1;
    const std::uint64_t allowed_searches = source_host ? 4 : 0;
    std::cout << (source_host ? "source host" : "kernel") << " bars=" << bars << " inserts=" << rows
              << " searches=" << searches << std::endl;
    if (rows != places || searches > allowed_searches)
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

    // Every new key takes the next number. The table keeps the newest key of each place, and
    // when that one is asked for again it gives the same number.
    static void callers() {
        Host host;
        host.pine_security_states_.try_emplace(0);
        host.reset_request_delivery_state();
        std::map<std::pair<int, std::int64_t>, std::pair<Key, std::uint64_t>> expected;
        std::set<std::uint64_t> hashes;
        std::uint64_t next = 1;
        const auto id = [&](const Key& key) {
            auto& newest = expected[{key.kind, key.first}];
            if (newest.second == 0 || !(newest.first == key)) newest = {key, next++};
            return newest.second;
        };
        const auto add = [&](const Key& key) {
            const auto number = id(key);
            if (host.request_caller_id(key) != number || host.request_caller_id(key) != number)
                throw std::runtime_error("site identity");
        };
        const auto compare_ids = [&] {
            const auto& ids = host.request_caller_ids_;
            if (ids.rows().size() != expected.size() || host.request_next_caller_ != next) {
                std::cerr << "NOT COMPARED rows=" << ids.rows().size() << '/' << expected.size()
                          << " next=" << host.request_next_caller_ << '/' << next << '\n';
                throw std::runtime_error("caller population");
            }
            auto row = ids.rows().begin();
            for (const auto& entry : expected) {
                const auto& [key, number] = entry.second;
                if (!(row->key == key) || row->caller != number) throw std::runtime_error("caller order");
                if (ids.find(key) != number) throw std::runtime_error("lost key");
                ++row;
            }
            BrokerStateHashSink sink;
            host.hash_host_extension(sink);
            if (!hashes.insert(sink.h).second) throw std::runtime_error("state hash without the callers");
        };
        for (int i = 0; i < 400; ++i) {
            const auto t = start + (i + 7 * (i / 83)) * minute;
            NativeDecisionContext decision{};
            decision.coordinate.interval_index = i;
            decision.coordinate.input_interval_index = i;
            decision.script_interval.open_ms = decision.input_interval.open_ms = t;
            decision.script_interval.last_traded_close_ms = t + minute;
            const bool tick = i >= 217;
            const auto chart_id = next++;
            const auto input_id = id({1, 0, i, t, static_cast<std::uint64_t>(tick ? i : t)});
            NativeInputContext bar{};
            bar.input_index = i;
            bar.input_interval = decision.input_interval;
            bar.script_interval = decision.script_interval;
            for (int revision = 0; revision < 2; ++revision) {
                const auto actual = tick ? host.request_input_caller(decision) : host.request_input_caller(bar);
                if (actual != input_id || host.request_body_caller(decision) != chart_id)
                    throw std::runtime_error("repeated chart or input id");
            }
            if (i % 5 == 4) add({5, 2, i / 5, 0});
            if (i % 7 == 6) add({5, 10, i / 7, 0});
            // Three slots inside each chart and a separate phase at the same slot.
            for (int child = 0; child < 3; ++child) add({5, 1, 3 * i + child, 0});
            if (i % 19 == 0) add({5, 1, 3 * i + 1, 1});
            if (i == 0 || i == 163 || i == 217) compare_ids();
        }
        // A request that asks first at the end takes its place between two others.
        add({5, 4, 0, 0});
        compare_ids();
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
    part("calendars", calendars);
    part("live", continue_live);
    return failed != 0;
}
