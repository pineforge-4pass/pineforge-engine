#include <pineforge/pineforge.h>
#include "../src/native_execution_consumer.hpp"
#include "../src/selected_capacity_csv_reader.hpp"
#include "../src/native_calendar_memo.hpp"
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>
#include <sstream>
#include <pineforge/native_host.hpp>
#include <pineforge/magnifier.hpp>
#include <pineforge/runtime_context.hpp>
#if __has_include(<pineforge/runtime_children.hpp>)
#include <pineforge/runtime_children.hpp>
#endif

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <iostream>
#include <tuple>
#include <stdexcept>
#include <vector>
#ifdef PF_MEMHOST_SOURCE
#include <pineforge/source/pine_strategy_host.hpp>
namespace pineforge::source {
struct ReportSinkEquityTestAccess {
    static void stage(PineStrategyHost& host) { host.stage_symbol_feed_views(); }
    static auto past_caller_limit(PineStrategyHost& host, std::size_t limit) {
        auto& ids = host.request_caller_ids_;
#if __has_include(<pineforge/detail/native_rows.hpp>)
        ids.set_limit(limit);
#endif
        // more than two default windows of distinct runs.
        constexpr int sites = 2051;
        std::vector<std::uint64_t> assigned;
        const std::string suffix("one\0two", 7);
        const auto named = host.request_caller_id({5, 0, 7, 0, 0, suffix});
        for (int i = 0; i < sites; ++i) {
            const int site = i % 2 ? sites - 1 - i / 2 : i / 2;
            assigned.push_back(host.request_caller_id({5, site, 7, 0, 0, {}}));
        }
        for (int i = sites; i-- > 0;) {
            const int site = i % 2 ? sites - 1 - i / 2 : i / 2;
            // a spilled identity is reused, never reassigned.
            if (host.request_caller_id({5, site, 7, 0, 0, {}}) != assigned[i])
                throw std::runtime_error("caller identity after rollover");
        }
        // the physical allowance is not a logical limit.
        if (ids.size() != sites + 1) throw std::runtime_error("caller count after rollover");
        // the additional textual coordinate must survive two rollovers.
        if (host.request_caller_id({5, 0, 7, 0, 0, suffix}) != named || named == assigned.front())
            throw std::runtime_error("caller suffix lost");
#if __has_include(<pineforge/detail/native_rows.hpp>)
        // only the active window remains in the map.
        if (ids.resident_runs() > limit) throw std::runtime_error("caller run window");
#endif
        std::vector<std::tuple<std::int64_t, std::string, std::uint64_t>> result;
        ids.for_each([&](const auto& key, std::int64_t, std::uint64_t id) {
            result.emplace_back(key.first, key.text, id);
        });
        // every site must be visited by the ordered fold.
        if (result.size() != sites + 1 || std::get<1>(result.at(1)) != suffix)
            throw std::runtime_error("caller traversal after rollover");
        return result;
    }
    static auto callers(PineStrategyHost& host, std::size_t limit) {
        auto& ids = host.request_caller_ids_;
#if __has_include(<pineforge/detail/native_rows.hpp>)
        ids.set_limit(limit);
#endif
        for (int i = 0; i < 500; ++i) {
            const auto site = 499 - i;
            for (int slot : {0, 1, 2})
                host.request_caller_id({5, site, slot, 0, 0, {}});
            host.request_caller_id({5, site, 1, 1, 0, {}});
        }
        std::vector<std::uint64_t> ordered;
        ids.for_each([&](auto key, std::int64_t slot, std::uint64_t caller) {
            key.second = slot;
            // Census 206: every older identity remains searchable after splits.
            if (ids.find(key) != caller) throw std::runtime_error("caller lookup");
            ordered.push_back(caller);
        });
#if __has_include(<pineforge/detail/native_rows.hpp>)
        // Memory rule: disjoint resident ranges fit the declared node count.
        if (ids.resident_runs() > limit) throw std::runtime_error("caller capacity");
#else
        // Census 206: count distinct sites in the actual logical traversal;
        // the original map needs at least one live node per site.
        std::size_t sites = 0;
        std::int64_t previous = -1;
        ids.for_each([&](const auto& key, auto, auto) {
            if (key.first != previous) { ++sites; previous = key.first; }
        });
        if (sites > limit) throw std::runtime_error("caller capacity");
#endif
        return ordered;
    }
};
}
#endif

// Count only allocations made inside a measured operation. The caller's
// input and the comparison population have already been constructed.
namespace allocation {
thread_local bool measuring = false;
thread_local std::size_t largest = 0;
thread_local std::size_t watched = 0, matches = 0;
void start(std::size_t bytes = 0) { largest = matches = 0; watched = bytes; measuring = true; }
std::size_t stop() { measuring = false; return largest; }
}
void* operator new(std::size_t n) {
    if (allocation::measuring && n == allocation::watched) ++allocation::matches;
    if (allocation::measuring) allocation::largest = std::max(allocation::largest, n);
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try { return ::operator new(n); } catch (...) { return nullptr; }
}
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }

// ScratchArray uses new[]. ASan's array allocator bypasses the scalar counter.
void* operator new[](std::size_t n) { return ::operator new(n); }
void* operator new[](std::size_t n, const std::nothrow_t& tag) noexcept {
    return ::operator new(n, tag);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t n) noexcept { ::operator delete(p, n); }
void operator delete[](void* p, const std::nothrow_t& tag) noexcept { ::operator delete(p, tag); }

namespace pineforge {
inline namespace engine_script_run_v22 {
struct NativeExecutionConsumerProbe {
    template<class Consumer>
    static auto shared(const Consumer& c, int) -> decltype(&c.callback_calendar() == &c.calendar_) {
        return &c.callback_calendar() == &c.calendar_;
    }
    template<class Consumer> static bool shared(const Consumer&, long) { return false; }
};
}
}

namespace {
using namespace pineforge;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Host final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    auto peaks() { return as_native_consumer(execution_consumer()).request_core().native_window_stats(); }
    std::vector<double> labels(std::size_t bytes) {
        CacheDefaults::NativeWindows limits;
#if __has_include(<pineforge/detail/native_rows.hpp>)
        limits.site_window_bytes = bytes;
#endif
        CacheDefaults{}.apply_native(*this, limits);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        std::vector<Bar> bars;
        for (int i = 0; i < 257; ++i)
            bars.push_back({100,110,90,100.0 + i % 10,1,1736121600000LL + 120000LL * i});
        // Census 160: many sites requesting one admitted feed.
        require(set_native_security_feed("2", bars.data(), static_cast<int>(bars.size())), "label feed");
        for (int i = 0; i < 12; ++i) register_security_eval(i, "2", "1");
        prepare_native_security_feeds(bars.data(), static_cast<int>(bars.size()));
        std::vector<double> values;
        for (auto& site : security_eval_states_) {
            const auto& labels = site.native_bars_by_label;
#if __has_include(<pineforge/detail/native_rows.hpp>)
            // Memory rule: the byte charge includes all sites sharing the file.
            require(labels.resident_bytes() <= bytes, "label allowance");
#else
            // Census 160: original maps held at least the bar payloads.
            require(labels.size() * sizeof(Bar) <= bytes, "resident label map");
#endif
            for (auto it = bars.rbegin(); it != bars.rend(); ++it) {
                Bar bucket{};
                bucket.timestamp = it->timestamp;
                // D6: lookups across all older slices must substitute the actual bar.
                require(substitute_native_security_bar(site, bucket), "label miss");
                values.push_back(bucket.close);
            }
        }
        return values;
    }
};

NativeRunSpec spec() {
    NativeRunSpec s;
    s.identity = {"memory", 1};
    s.input_tf = s.script_tf = "1";
    s.timezone = "UTC";
    s.session = "24x7";
    s.tickerid = "sample";
    s.initial_capital = 10000;
    s.point_value = s.account_fx = 1;
    return s;
}

template<class Policy>
auto tick_limit(Policy& p, std::size_t bytes, int) -> decltype(p.tick_chunk_bytes = bytes, void()) {
    p.tick_chunk_bytes = bytes;
}
template<class Policy> void tick_limit(Policy&, std::size_t, long) {}

template<class Stats>
auto tick_rows(Stats stats, std::size_t, int) -> decltype(stats.ticks.rows) {
    return stats.ticks.rows;
}
// Census 120: the original C conversion reserves and fills the whole batch.
template<class Stats> std::size_t tick_rows(Stats, std::size_t n, long) {
    return allocation::matches ? n : 0;
}

auto curve(bool c_input) {
    Host host;
    // D3: the C and owning C++ forms admit the same run.
    require(host.configure_native(spec()).status == NativeSetupStatus::Applied, "FX spec");
    NativeFxCurve fx;
    for (int i = 0; i < 4099; ++i) {
        fx.effective_from_ms.push_back(1736121596000LL + i);
        fx.account_per_quote.push_back(1.0 + i / 8192.0);
    }
    if (c_input) {
        pf_native_fx_curve_v1 input{sizeof(input), static_cast<std::uint32_t>(fx.account_per_quote.size()),
            fx.effective_from_ms.data(), fx.account_per_quote.data()};
        auto* handle = static_cast<BacktestEngine*>(&host);
        allocation::start(input.n * sizeof(double));
        const int status = strategy_configure_native_fx_curve_v1(handle, &input);
        allocation::stop();
        // Census 121,122: exactly the two owned destination arrays, no translation pair.
        require(status == 0 && allocation::matches == 2, "FX conversion arrays");
        fx.account_per_quote.back() = -1;
        pf_native_fx_curve_error_t error{};
        std::uint64_t index{};
        // D6: the invalid replacement must leave the prior curve installed.
        require(strategy_configure_native_fx_curve_ext_v1(handle, &input, &error, &index) == -1
                && error == PF_NATIVE_FX_CURVE_ERROR_NOT_FINITE_POSITIVE && index == input.n - 1,
                "FX refusal");
    } else {
        // D3: existing owning setter is the output oracle.
        require(host.configure_native_fx_curve(fx).status == NativeSetupStatus::Applied, "owned curve");
    }
    return host.broker_state_hash();
}

std::uint64_t tick_batch(std::size_t bytes) {
    Host host;
    CacheDefaults::NativeWindows limits;
    tick_limit(limits, bytes, 0);
    CacheDefaults{}.apply_native(host, limits);
    // D1: the host input must be admitted under either allowance.
    require(host.configure_native(spec()).status == NativeSetupStatus::Applied, "tick setup");
    const Bar warm{100, 100, 100, 100, 1, 1736121600000LL};
    // Census 120: exercise a realtime batch.
    require(host.stream_begin(&warm, 1, "1", "1"), "tick warmup");
    std::vector<pf_trade_tick_t> ticks(257);
    for (std::size_t i = 0; i < ticks.size(); ++i)
        ticks[i] = {warm.timestamp + 60000 + static_cast<std::int64_t>(i), i + 1,
                    100.0 + i % 5, 1.0};
    auto push = [&] {
        return strategy_stream_push_ticks(static_cast<BacktestEngine*>(&host), ticks.data(),
                                          static_cast<int>(ticks.size()));
    };
    ticks.back().quantity = -1;
    // Census 120: preflight rejects a bad tail before consuming the first sequence.
    require(push() == -1, "invalid tail accepted");
    ticks.back().quantity = 1;
    allocation::start(ticks.size() * sizeof(TradeTick));
    const int rc = push();
    allocation::stop();
    // Census 120: resubmitting the entire corrected batch must work.
    require(rc == 0, "tick batch refused");
    const auto rows = tick_rows(host.peaks(), ticks.size(), 0);
    // Memory rule, census 120: peak converted rows fit the configured chunk.
    require(rows && rows <= bytes / sizeof(TradeTick), "resident tick batch exceeds chunk");
    // D6: compare the completed stream, including the final forming bar.
    require(host.stream_end(true), "tick completion");
    return host.broker_state_hash();
}
template<class Windows>
auto snapshot_limit(Windows& w, std::size_t bytes, int)
    -> decltype(w.snapshot_window_bytes = bytes, void()) { w.snapshot_window_bytes = bytes; }
template<class Windows> void snapshot_limit(Windows&, std::size_t, long) {}

template<class Stats>
auto check_snapshots(const Stats& stats, std::size_t bytes, int)
    -> decltype(stats.working_snapshot, void()) {
    for (const auto& peak : {stats.working_snapshot, stats.lot_snapshot}) {
        // Memory rule, census 125-126: both physical snapshots must fit.
        require(peak.rows && peak.rows * peak.width <= bytes, "snapshot overflow");
    }
    // Census 127: StoredOpeningRange keeps one handle and spills the rest.
    require(stats.owner_handles.rows == 1, "owner handle overflow");
}
template<class Stats> void check_snapshots(const Stats&, std::size_t bytes, long) {
    // Census 125: the original length query reserves all native rows.
    require(allocation::matches && allocation::watched <= bytes, "working snapshot capacity");
}

struct Snapshots {
    static constexpr int count = 24;
    pf_strategy_t handle = nullptr;
    int bars = 0;
    std::string label = std::string(2048, 'L');
    std::vector<std::int64_t> days;
    static int bar(void* user, const pf_bar_t*, const pf_native_decision_v1* decision) {
        auto& self = *static_cast<Snapshots*>(user);
        self.days.push_back(decision->session_day_ordinal);
        self.days.push_back(decision->next_input_session_day_ordinal);
        auto handle = self.handle;
        pf_native_request_v1 r{};
        r.struct_size = sizeof(r);
        r.version = PF_NATIVE_API_VERSION;
        r.label = self.label.c_str();
        r.comment = "snapshot";
        r.intent_value = 1;
        if (++self.bars == 1) {
            r.intent = PF_NATIVE_INTENT_TRANSACT;
            for (int i = 0; i < count; ++i) {
                r.trigger = PF_NATIVE_TRIGGER_MARKET;
                r.p1 = 0;
                // Census 126: create independent lots for the marked snapshot.
                if (strategy_native_submit_v1(handle, &r, nullptr, nullptr) != PF_NATIVE_OK) return 1;
                r.trigger = PF_NATIVE_TRIGGER_LIMIT;
                r.p1 = 10;
                // Census 125: fill the working snapshot with standing requests.
                if (strategy_native_submit_v1(handle, &r, nullptr, nullptr) != PF_NATIVE_OK) return 1;
            }
        } else if (self.bars == 2) {
            // Census 126: one lot for each market request.
            if (strategy_native_open_lot_count_v1(handle, 107) != count) return 1;
            std::uint64_t openings[count]{};
            pf_native_open_lot_v1 lot{};
            lot.struct_size = sizeof(lot);
            for (int i = 0; i < count; ++i) {
                // D4: use the original indexed getters.
                if (strategy_native_open_lot_get_v1(handle, i, &lot) != PF_NATIVE_OK) return 1;
                openings[i] = lot.entry_incarnation;
            }
            r.intent = PF_NATIVE_INTENT_REDUCE;
            r.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
            r.trigger = PF_NATIVE_TRIGGER_LIMIT;
            r.p1 = 250;
            r.owner = PF_NATIVE_OWNER_BIND_OPENINGS;
            r.owner_n = count;
            r.owner_incarnations = openings;
            r.owner_cycle = lot.cycle;
            // Census 127: submit one owner spanning the full lot population.
            if (strategy_native_submit_v1(handle, &r, nullptr, nullptr) != PF_NATIVE_OK) return 1;
        }
        return 0;
    }
};

auto snapshots(std::size_t bytes) {
    Snapshots s;
    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof(callbacks);
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.on_bar = Snapshots::bar;
    callbacks.user = &s;
    s.handle = strategy_native_host_create_v1(&callbacks);
    std::unique_ptr<void, decltype(&strategy_native_host_free)> owner(s.handle, strategy_native_host_free);
    // D4: a real C host owns the two snapshots.
    require(s.handle != nullptr, "create snapshot host");
    auto& host = *static_cast<NativeStrategyHost*>(static_cast<BacktestEngine*>(s.handle));
    CacheDefaults::NativeWindows limits;
    snapshot_limit(limits, bytes, 0);
    CacheDefaults{}.apply_native(host, limits);
    // D1: both windows admit the same spec.
    auto config = spec();
    for (int i = 0; i < 32; ++i) {
        if (i == 0) config.session.clear();
        else config.session += ',';
        config.session += "0000-0000";
    }
    // Census 128: a long valid session should not require a second C calendar.
    require(host.configure_native(config).status == NativeSetupStatus::Applied, "snapshot spec");
    const Bar bars[]{{100,100,100,100,1,1736121600000LL}, {101,101,101,101,1,1736121660000LL},
                     {102,102,102,102,1,1736121720000LL}};
    host.run(bars, 3);
    // Census 125-127: the callbacks must have completed.
    require(host.native_state().kind == NativeLifecycleKind::Completed, "snapshot callbacks");
    allocation::start((s.count + 1) * sizeof(NativeWorkingRequest));
    const auto n = strategy_native_working_len_v1(s.handle);
    allocation::stop();
    // Census 125: one reduce plus the original resting orders.
    require(n == s.count + 1, "working population");
    const char* label = nullptr;
    const char* comment = nullptr;
    std::vector<double> result;
    for (int i = s.count; i >= 0; --i) {
        pf_native_working_v1 row{};
        row.struct_size = sizeof(row);
        // D4: read the snapshot in reverse order.
        require(strategy_native_working_get_v1(s.handle, i, &row) == PF_NATIVE_OK, "working row");
        if (i == s.count) {
            // Census 127: preserve the entire owner relation.
            require(row.owner_n == s.count, "owner population");
            label = row.label;
        } else {
            pf_native_open_lot_v1 lot{};
            lot.struct_size = sizeof(lot);
            // D4: the marked snapshot survives later book updates.
            require(strategy_native_open_lot_get_v1(s.handle, i, &lot) == PF_NATIVE_OK, "lot row");
            if (!comment) comment = lot.entry_comment;
            result.push_back(lot.unrealized_pnl);
        }
        result.push_back(row.p1);
    }
    // D2: pointers obtained before the other indexed reads must remain usable.
    require(label && comment && label == s.label && std::strcmp(comment, "snapshot") == 0, "text lifetime");
    check_snapshots(NativeExecutionConsumer::bound(host).request_core().native_window_stats(), bytes, 0);
    // Census 128: zero additional callback calendars, independent of session length.
    require(NativeExecutionConsumerProbe::shared(NativeExecutionConsumer::bound(host), 0),
            "calendar copied");
    return std::make_tuple(host.broker_state_hash(), result, s.days);
}
void validation_keys() {
    std::vector<NativeInstrumentFeed> feeds(513);
    for (std::size_t i = 0; i < feeds.size(); ++i) {
        feeds[i].instrument = std::to_string(i);
        feeds[i].tf = "1D";
    }
    feeds.back().instrument = feeds.front().instrument;
    feeds.back().tf = "D";
    const auto duplicate = validate_native_instrument_feeds({feeds.front(), feeds.back()});
    allocation::start();
    const auto checked = validate_native_instrument_feeds(feeds);
    const auto feed_bytes = allocation::stop();
    // Census 146: compare the last key with the first even for alternate spellings.
    require(!duplicate && checked.error == duplicate.error && checked.field == duplicate.field,
            "duplicate instrument detection");
    // Memory rule: the validation cursor needs at most two period objects.
    require(feed_bytes <= 2 * sizeof(native_calendar::Timeframe), "feed validation directory");

    std::vector<NativeTimeframeSubscription> subscriptions(513);
    for (auto& row : subscriptions) row.tf = "2";
    subscriptions.front().authoritative_bars.push_back({1,1,1,1,1,0});
    subscriptions.back().authoritative_bars.push_back({2,2,2,2,1,0});
    const auto conflict = validate_native_timeframe_subscriptions(
        {subscriptions.front(), subscriptions.back()}, "1", false);
    allocation::start();
    const auto actual = validate_native_timeframe_subscriptions(subscriptions, "1", false);
    const auto pair_bytes = allocation::stop();
    // Census 147-148: keep conflict field and error across intervening empty series.
    require(!conflict && actual.error == conflict.error && actual.field == conflict.field, "pairing error");
    // Memory rule: one prior ordinal and two current periods, no parallel key arrays.
    require(pair_bytes <= 2 * sizeof(native_calendar::Timeframe) + sizeof(std::size_t), "pairing directory");
}

void calculation_points() {
    using namespace native_calc;
    std::vector<Event> events(4097);
    for (std::size_t i = 0; i < events.size(); ++i) events[i] = {EventKind::Tick, static_cast<std::int64_t>(i)};
    const BarClock clock = [](std::int64_t, Slot& slot) {
        slot = Slot{10000, true};
        return true;
    };
    auto plan = [&](std::size_t bytes) {
#if __has_include("../src/native_rows.hpp")
        return plan_schedule({}, kCadenceBarClose | kCadenceTick, events.data(), events.size(),
                             clock, true, bytes);
#else
        (void)bytes;
        return plan_schedule({}, kCadenceBarClose | kCadenceTick, events.data(), events.size(), clock, true);
#endif
    };
    const auto small = plan(3 * sizeof(Point));
    const auto wide = plan(events.size() * sizeof(Point));
    // Census 149: each tick emits a calculation and the full plan stays addressable.
    require(small.status == Status::Ok && wide.status == Status::Ok && small.points.size() == events.size()
            && small.count == wide.count && small.after.tie() == wide.after.tie(), "schedule counts");
    // Memory rule: spill the prefix at three points.
    require(small.points.capacity() <= 3, "schedule window");
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto a = small.points[i], b = wide.points[i];
        // D6: compare all fields in emission order, excluding padding.
        require(std::tie(a.event_index,a.event,a.bar_key,a.calc_ordinal,a.calc,a.at_ms,a.phase,a.finality)
             == std::tie(b.event_index,b.event,b.bar_key,b.calc_ordinal,b.calc,b.at_ms,b.phase,b.finality),
                "calculation point");
    }
}
void csv_fields() {
    using namespace pineforge::detail::selected_capacity;
    auto read = [](std::size_t n) {
        std::string zeros(n, '0');
        std::istringstream input("timestamp,open,high,low,close,volume," + zeros + "\n"
            + zeros + "7,1." + zeros + "1,2,1,1,1" + zeros + "e-" + std::to_string(n) + ",\n");
        CsvReader reader(input);
        allocation::start();
        const auto header = reader.read_header();
        const auto row = reader.next();
        const auto largest = allocation::stop();
        // Census 152: valid oversized fields and ignored header names are not truncated.
        require(header.status == CsvStatus::Ok && row.status == CsvStatus::Ok, "CSV admission");
        // Memory rule: no field-shaped heap allocation above the 64 KiB record window.
        require(largest <= 65536, "CSV field high water");
        return std::make_tuple(row.bar.timestamp, row.bar.open, row.bar.volume);
    };
    // D6: the short exact spelling supplies the same rounded values.
    require(read(150000) == read(100), "CSV numeric output");
}
void subdivision() {
    for (const auto bar : {Bar{100,102,98,100,37,60000}, Bar{99,99,99,99,7,0},
                           Bar{100,104,97,102,33,0}}) {
        for (int ratio : {2, 3, 7, 4098}) {
            const auto prices = sample_price_path(bar, ratio + 1, MagnifierDistribution::ENDPOINTS);
            const auto volume = bar.volume / ratio;
            int i = 0;
            allocation::start();
#if __has_include(<pineforge/runtime_children.hpp>)
            const auto children = runtime_children(bar, {ratio, 1});
#else
            const auto children = runtime_subdivide(bar, {ratio, 1});
#endif
            for (const auto& row : children) {
                // Census 166: use the original price sampler as the endpoint oracle.
                require(i < ratio && row.open == prices[i] && row.close == prices[i+1], "endpoint");
                // Census 167: preserve the ordered timestamps and last remainder.
                require(row.timestamp == bar.timestamp + 1000LL * i
                        && row.volume == (i + 1 == ratio ? bar.volume - volume * (ratio - 1) : volume),
                        "child order or remainder");
                ++i;
            }
            const auto bytes = allocation::stop();
            // Memory rule: the child and adjacent endpoints fit in fixed stack storage.
            require(i == ratio && bytes == 0, "subdivision allocation");
        }
    }
}
#ifdef PF_MEMHOST_SOURCE
struct SourceHost : source::PineStrategyHost {
    int site_count = 0;
    int calls = 0;
    SourceHost() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.src_series_active = false;
        configure_pine_strategy(config);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < site_count; ++i) register_security_eval(i, "2", input_tf_, false, false);
    }
    void on_source_bar(const Bar&) override {}
    void evaluate_security(int, const Bar&, bool) override { ++calls; }
    auto lend() {
        constexpr int total = 80;
        const std::string column(1024, 'x');
        for (int i = 0; i < total; ++i) {
            const auto name = std::to_string(i);
            // Census 201-202: legal empty feeds with names beyond one text window.
            require(set_symbol_feed(name, "1", nullptr, nullptr, 0)
                && set_symbol_feed_column(name, "1", column, nullptr, 0), "feed installation");
        }
        const Bar chart{100,100,100,100,1,1736121600000LL};
        const auto execute = [&] {
            run(&chart, 1, "1", "1");
            // Census 201: one directory after commit, the spec owns it.
            require(symbol_feeds_lent_ && symbol_feeds_.empty(), "duplicate lent directory");
            const auto* active = native_state().spec;
            // D6: the spec exposes all names and every column even on the second run.
            require(active && active->instrument_feeds.size() == total
                && active->instrument_feeds.back().columns.at(0).name == column, "lent column");
            return native_instrument_feeds_digest(active->instrument_feeds);
        };
        const auto first = execute();
        // D6: restore and re-lend preserve the feed digest.
        require(execute() == first, "re-lent feed digest");
    }
    std::vector<std::int64_t> deliveries(std::size_t bytes) {
        CacheDefaults::NativeWindows w;
#if __has_include(<pineforge/detail/native_rows.hpp>)
        w.delivery_window_bytes = bytes;
#endif
        CacheDefaults{}.apply_native(*this, w);
        constexpr int depth = 1301;
        std::vector<std::unique_ptr<source::PineRequestDeliveryScope>> scopes;
        for (int i = 0; i < depth; ++i) {
            source::PineRequestDelivery delivery;
            delivery.requested_slot = i;
            scopes.push_back(std::make_unique<source::PineRequestDeliveryScope>(*this, i, delivery, i));
        }
        const auto& stack = request_delivery_stack_;
        // Census 208: older deliveries must not increase the resident frame capacity.
        require(stack.capacity() * sizeof(stack.back()) <= bytes, "delivery capacity");
        std::vector<std::int64_t> slots;
        for (int i : {0, 10, depth / 2, depth - 1}) slots.push_back(current_request_delivery(i).requested_slot);
        while (!scopes.empty()) {
            // D6: every restored frame is the immediately preceding caller.
            require(stack.back().sec_id == static_cast<int>(scopes.size() - 1), "delivery pop");
            scopes.pop_back();
        }
        return slots;
    }
    auto directories() {
        constexpr int n = 2273;
        constexpr int mappings = 20003;
        for (int i = 0; i < mappings; ++i) foreign_security_series_.push_back(i);
        // Census 188: subscription ids must survive indexed prefix reads.
        for (int i = mappings; i-- > 0;) require(foreign_security_series_[i] == i, "foreign index");
        // Memory rule: fixed 64 KiB window, independent of caller ordinals.
        require(foreign_security_series_.capacity() * sizeof(int) <= 65536, "series capacity");
        for (int i = 0; i < n; ++i) {
            // Census 193: even empty feeds own view positions.
            require(set_symbol_feed_borrowed(std::to_string(i), "1", nullptr, nullptr, 0), "empty feed");
        }
        // Census 193: view slots use the bounded window.
        require(symbol_feed_views_.capacity() * sizeof(BorrowedFeedSlot) <= 65536, "feed view capacity");
        allocation::start(n * sizeof(const NativeInstrumentFeedView*));
        source::ReportSinkEquityTestAccess::stage(*this);
        allocation::stop();
        // Census 205: only the consumer's final slot table may remain.
        require(allocation::matches == 1, "duplicate view slots");
        allocation::start(n * sizeof(NativeInstrumentFeedView));
        source::ReportSinkEquityTestAccess::stage(*this);
        allocation::stop();
        // Census 204: the adapter must not materialize a second descriptor array.
        require(!allocation::matches, "duplicate view descriptors");
        return symbol_feed_views_[0].present && symbol_feed_views_[n - 1].present;
    }

    template<class Table>
    static auto resident(const Table& t, int) -> decltype(t->capacity()) { return t->capacity(); }
    template<class Table>
    static auto resident(const Table& t, long) { return t.size(); }
    auto announcement(std::size_t bytes) {
        CacheDefaults::NativeWindows w;
#if __has_include(<pineforge/detail/native_rows.hpp>)
        w.calendar_window_bytes = bytes;
#endif
        CacheDefaults{}.apply_native(*this, w);
        constexpr int n = 97;
        set_syminfo_metadata("symbol_calendar_days", n);
        for (int i = n; i-- > 0;) {
            set_syminfo_metadata("symbol_calendar_open:" + std::to_string(i), i * 86400000LL);
            set_syminfo_metadata("symbol_calendar_close:" + std::to_string(i), (i + 1) * 86400000LL);
        }
        set_syminfo_metadata("symbol_calendar_open:0", 1);
        // Census 210-211: the sorted indexes have separate equal windows.
        require(resident(symbol_calendar_opens_, 0) * 16 <= bytes
             && resident(symbol_calendar_closes_, 0) * 16 <= bytes, "calendar metadata window");
        install_symbol_calendar_metadata();
        // D6: last writer wins even when it replaces a spilled index.
        require(symbol_calendar().size() == n && symbol_calendar().front().first == 1, "calendar replace");
        script_tf_ = "1";
        script_tf_seconds_ = 60;
        // The trading legs and the bar grid use the same symbol hours.
        set_syminfo_session("0000-0010,0020-0030,0040-0000");
        session_flag_calendar_ = native_calendar::parse_session(syminfo_.session, syminfo_.timezone);
        const auto before = symbol_calendar_open_before(35 * 60000);
        const auto after = symbol_calendar_open_from(35 * 60000);
        // Census 213: skip the break, taking the previous and next leg grids.
        require(before == 29 * 60000 && after == 40 * 60000, "calendar leg grid");
        return symbol_calendar();
    }
};

void recorded_series_ownership() {
    using Row = source::RecordedSeriesRow;
    using Projection = pineforge::detail::FeedProjection<Row>;
    struct Provider final : FeedReader<Row> {
        std::size_t size() const noexcept override { return 1; }
        void read(std::size_t first, Row* dst, std::size_t count) const override {
            if (first || count != 1) throw std::out_of_range("one-row provider");
            *dst = {1736121600000LL, 42.5};
        }
    };
    struct TapeHost final : SourceHost {
        auto tape(const std::string& key) const { return recorded_series_.at(key).rows[0]; }
        std::uint64_t used() const {
            std::uint64_t resident{}, bypass{};
            // read current storage from the shared cache budget.
            require(report_cache_stats(&resident, &bypass) == 0, "series accounting unavailable");
            return resident;
        }
    };
    const std::string key(8192, 'k');
    const std::int64_t open = 1736121600000LL;
    const double price = 42.5;
    std::weak_ptr<const FeedReader<Row>> lifetime;
    {
        TapeHost host;
        const auto baseline = host.used();
        // even an empty named tape is a live object.
        require(host.set_recorded_series(key, nullptr, nullptr, 0, 0), "empty tape");
        const auto owned = host.used();
        // include the key, projection and built-in one-page provider.
        require(owned >= baseline + key.size() + sizeof(source::RecordedSeries)
                + sizeof(pineforge::detail::ResidentFeedReader<Row>), "uncharged tape");
        auto provider = std::make_shared<Provider>();
        lifetime = provider;
        // replacing the same name releases its original provider.
        require(host.set_recorded_series_reader(key, provider, Projection::page_bytes()), "reader tape");
        provider.reset();
        const auto cold = host.used();
        // the immutable reader is retained and the old page is gone.
        require(!lifetime.expired() && cold < owned, "reader replacement accounting");
#ifdef PINEFORGE_HAS_RECORDED_READER_CHARGE
        auto alias = lifetime.lock();
        // host-declared provider bytes are additional to the engine-owned wrapper.
        require(host.set_recorded_series_reader_with_bytes(key, alias, sizeof(Provider), Projection::page_bytes())
                && host.used() == cold + sizeof(Provider), "external reader charge");
        // removing the declaration releases exactly those bytes.
        require(host.set_recorded_series_reader(key, alias, Projection::page_bytes())
                && host.used() == cold, "reader charge not replaced");
        alias.reset();
#endif
        const auto row = host.tape(key);
        // charge a lazy line with its tags, not an unallocated allowance.
        require(row.open_ms == open && row.value == price && host.used() == cold + Projection::page_bytes(),
                "lazy tape line");
        const auto hot = host.used();
        // refused replacement keeps the prior owner and charge.
        require(!host.set_recorded_series_reader(key, nullptr) && !lifetime.expired()
                && host.used() == hot, "failed replacement dropped reader");
        // release the reader and its line when an array replaces it.
        require(host.set_recorded_series(key, &open, &price, 1, 0) && lifetime.expired(),
                "reader not released");
        const auto replaced = host.used();
        // repeated replacements never accumulate old provider charges.
        for (int i = 0; i < 32; ++i) {
            // one live object per name; its row stays readable on bypass.
            require(host.set_recorded_series(key, &open, &price, 1, 0)
                    && host.used() == replaced && host.tape(key).value == price, "stale tape charge");
        }
        auto last = std::make_shared<Provider>();
        lifetime = last;
        // adding a second name keeps both live.
        require(host.set_recorded_series_reader("second", last, 0) && host.used() > replaced,
                "second live tape");
        last.reset();
        // the caller may release its own shared reference.
        require(!lifetime.expired(), "premature reader release");
    }
    // the host's destruction drops the final live reader.
    require(lifetime.expired(), "reader outlived host");
    TapeHost short_name, long_name;
    // compare hosts differing only by the external name allocation.
    require(short_name.set_recorded_series("x", &open, &price, 1, 0)
            && long_name.set_recorded_series(key, &open, &price, 1, 0), "paired tape install");
    const auto extra = long_name.used() - short_name.used();
    // the longer key must be charged before admission.
    require(extra >= key.size(), "missing tape name");
    const Bar bar{100,100,100,100,1,open};
    for (int round = 0; round < 2; ++round) {
        short_name.run(&bar, 1, "1", "1");
        long_name.run(&bar, 1, "1", "1");
        // a run reset neither forgets nor charges the name twice.
        require(short_name.native_state().kind == NativeLifecycleKind::Completed
                && long_name.native_state().kind == NativeLifecycleKind::Completed
                && long_name.used() == short_name.used() + extra, "tape charge across runs");
    }
}

int aux_routes(int count) {
    SourceHost host;
    host.site_count = count;
    const Bar bars[]{{100,100,100,100,1,1736121600000LL}, {101,101,101,101,1,1736121660000LL},
                     {102,102,102,102,1,1736121720000LL}, {103,103,103,103,1,1736121780000LL}};
    const Bar chart[]{bars[0], bars[2]};
    // Census 177: supply an auxiliary slice to all registered sites.
    require(host.set_aux_security_feed(bars, 4, "1"), "auxiliary feed");
    allocation::start(29 * sizeof(std::uint64_t));
    host.run(chart, 2, "2", "2");
    allocation::stop();
    // Census 177: 29 words would hold the old bitmap for the wide run.
    require(allocation::matches == 0 && host.calls > 0, "auxiliary routing bitmap");
    return host.calls;
}
#endif
std::string repeated_hours(int n) {
    std::string text = "0900-1100,1300-1600";
    while (--n > 0) text += ",0900-1100,1300-1600";
    return text;
}

void past_calendar_limit() {
    namespace nc = native_calendar;
    // there can be 720 disjoint minute runs, but any
    // number of raw spans. Only the declaration after 720 fills the gap.
    constexpr std::int64_t day = 1736121600000LL;
    const auto clock = [](int minute) {
        return std::to_string(10000 + 100 * (minute / 60) + minute % 60).substr(1);
    };
    std::string hours;
    for (int minute = 0; minute < 1440; minute += 2) {
        if (!hours.empty()) hours += ',';
        hours += clock(minute) + "-" + clock(minute + 1);
    }
    hours += ",2359-2400";
    const auto calendar = nc::parse_session(hours, "UTC");
    // admission keeps the late declaration as well.
    require(calendar && calendar->windows().size() == 721, "span 721 missing");
    nc::SessionDayMemo memo;
    const auto exact = nc::session_day_at(*calendar, day);
    const auto cached = nc::session_day_at(*calendar, day, memo);
    // the final minute must extend the last span to midnight.
    require(exact && cached && exact->spans.size() == 720 && exact->spans == cached->spans
            && exact->spans.back().second == day + 86400000, "late span was truncated");
    // the separate break-endpoint path sees the same close.
    require(session_period_close_ms(day, "UTC", hours, CalendarPeriod::DAY)
            == exact->spans.back().second, "late break close");
    struct DayHost final : NativeStrategyHost {
        std::vector<std::tuple<std::int64_t, bool, bool, bool>> seen;
        void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
            seen.emplace_back(bar.timestamp, context.in_session, context.opens_session_day,
                              context.closes_session_day);
        }
    };
    const auto run = [&](std::size_t bytes) {
        DayHost host;
        CacheDefaults::NativeWindows windows;
        windows.calendar_cache_bytes = bytes;
        CacheDefaults{}.apply_native(host, windows);
        auto s = spec();
        s.session = hours;
        // no calendar count refusal on either route.
        require(host.configure_native(s).status == NativeSetupStatus::Applied, "span admission");
        const Bar bars[]{{100,100,100,100,1,day}, {101,101,101,101,1,day + 86280000},
                         {102,102,102,102,1,day + 86340000}};
        host.run(bars, 3);
        // both runs must deliver all bars including the last minute.
        require(host.native_state().kind == NativeLifecycleKind::Completed && host.seen.size() == 3
                && std::get<1>(host.seen.back()), "span delivery");
        return std::make_pair(host.seen, host.broker_state_hash());
    };
    // compare exact recomputation with wide certificate storage.
    require(run(0) == run(1024 * 1024), "calendar rollover values");
}

void calendar_days() {
    namespace nc = native_calendar;
    const auto text = repeated_hours(5000);
    const auto short_text = repeated_hours(1);
    const auto clock = nc::parse_session(text, "UTC");
    const auto plain = nc::parse_session(short_text, "UTC");
    // D6: preserve all declarations even when their union is short.
    require(clock && plain && clock->windows().size() == 10000, "calendar admission");
    const auto at = 1736121600000LL + 10 * 3600000LL;
    const auto reference = nc::session_day_at(*plain, at);
    allocation::start();
    const auto value = nc::session_day_at(*clock, at);
    const auto bytes = allocation::stop();
    // Census 233,235: 720 runs is the maximum in a 1440-minute civil union.
    require(bytes <= 720 * 16 && value && reference && value->spans == reference->spans,
            "civil span storage");
    nc::SessionDayMemo memo;
    const auto cached = nc::session_day_at(*clock, at, memo);
    // Census 234: each memo slot shares the same geometric bound.
    require(cached && cached->spans == reference->spans
            && memo.retained_span_capacity() <= 720 * nc::SessionDayMemo::kDayCapacity, "memo spans");
    nc::WindowText tokens;
    // Census 236: parsing retains all records, with a bounded resident tail.
    require(nc::read_windows(text, tokens) && tokens.windows.size() == 10000
            && tokens.windows.capacity() * sizeof(nc::WindowText::Range) <= 65536, "parse window");
    const auto close = session_period_close_ms(at, "UTC", short_text, CalendarPeriod::DAY);
    (void)nc::kept_calendar(text, "UTC");
    allocation::start(2 * 10000 * sizeof(int));
    const auto wide_close = session_period_close_ms(at, "UTC", text, CalendarPeriod::DAY);
    allocation::stop();
    // Census 219,220: no two-int-per-window heap arrays for breaks.
    require(allocation::matches == 0 && wide_close == close, "break arrays");
    allocation::start(text.size() + 1);
    TimeframeAggregator agg("D", "1", "UTC", text);
    allocation::stop();
    // Census 230: the aggregator owns its anchor; no four thread-local copies.
    require(allocation::matches < 4, "clock text");
    const auto tf = nc::parse_timeframe("1M");
    // Census 232: asking a long period must not retain an unlimited day prefix.
    require(tf.has_value(), "month clock");
    const auto window = nc::interval_containing(*clock, *tf, at);
#if __has_include(<pineforge/detail/native_rows.hpp>)
    // Census 232: retained storage, including span buffers, is charged by bytes.
    require(window && nc::interval_day_bytes(*clock) <= CacheDefaults::calendar_context_bytes, "day bytes");
#else
    require(window.has_value(), "month interval");
#endif
}

void argument_windows() {
    const auto long_text = repeated_hours(4096);
    const auto short_text = repeated_hours(1);
    const auto at = 1736121600000LL + 10 * 3600000LL;
    for (const auto zone : {"UTC", "America/New_York"}) {
        const auto short_value = timeframe_time(at, "15", short_text, zone, "15", "UTC");
        (void)native_calendar::kept_calendar(long_text, zone);
        allocation::start(8192 * 3 * sizeof(int));
        const auto value = timeframe_time(at, "15", long_text, zone, "15", "UTC");
        allocation::stop();
        // D6: equal windows answer the same instant in both timezones.
        require(value == short_value, "argument time");
#if __has_include(<pineforge/detail/native_rows.hpp>)
        // Census 244,246,247: count the parsed ranges, both day lists and occurrences together.
        require(native_calendar::argument_window_bytes(long_text, zone, at)
                    <= CacheDefaults::calendar_argument_bytes, "argument window");
#else
        // Census 244: the original vector stores every argument window.
        require(!allocation::matches, "unbounded argument window");
#endif
    }
}
} // namespace

int main() {
    int errors = 0;
    const auto check = [&](const char* name, auto run) {
        try {
            run();
        } catch (const std::exception& error) {
            allocation::stop();
            std::cerr << name << " FAIL: " << error.what() << '\n';
            ++errors;
        }
    };
    check("tick_batch", [] {
        // D6: the wide-window run supplies the continuation digest.
        require(tick_batch(3 * sizeof(TradeTick)) == tick_batch(65536), "tick digest");
    });
    check("curve", [] {
        // D6: compare both staged digests.
        require(curve(true) == curve(false), "FX digest");
    });
    check("snapshots", [] {
        // D6: compare C rows and hash with fully resident row windows.
        require(snapshots(512) == snapshots(65536), "C snapshots");
    });
    check("validation_keys", validation_keys);
    check("calculation_points", calculation_points);
    check("csv_fields", csv_fields);
    check("labels", [] {
        // D6: compare every label substitution with the wide window.
        require(Host{}.labels(256) == Host{}.labels(262144), "feed label values");
    });
    check("subdivision", subdivision);
#ifdef PF_MEMHOST_SOURCE
    check("aux_routes", [] {
        // D6: each independent evaluation site receives the same delivery count.
        require(aux_routes(29 * 64) == 29 * 64 * aux_routes(1), "auxiliary deliveries");
    });
    check("directories", [] {
        // Census 193-205: borrowed empty feeds retain their slot identity at both ends.
        require(SourceHost{}.directories(), "borrowed slot identity");
    });
    check("lend", [] { SourceHost{}.lend(); });
    check("callers", [] {
        SourceHost small_catalog, wide_catalog;
        // D6: compare traversal in digest order across all spill boundaries.
        require(source::ReportSinkEquityTestAccess::callers(small_catalog, 37)
             == source::ReportSinkEquityTestAccess::callers(wide_catalog, 4096), "caller order");
    });
    check("deliveries", [] {
        // D6: deep lookups match a fully resident stack.
        require(SourceHost{}.deliveries(512) == SourceHost{}.deliveries(1048576), "nested delivery");
    });
    check("announcement", [] {
        // D6: compare every installed pair against a fully resident announcement.
        require(SourceHost{}.announcement(64) == SourceHost{}.announcement(65536), "calendar days");
    });
#endif
    check("calendar_days", calendar_days);
    check("past_calendar_limit", past_calendar_limit);
#ifdef PF_MEMHOST_SOURCE
    check("past_caller_limit", [] {
        SourceHost normal, wide;
        // compare more than 1024 disjoint runs with a fully resident catalog.
        require(source::ReportSinkEquityTestAccess::past_caller_limit(normal, 1024)
             == source::ReportSinkEquityTestAccess::past_caller_limit(wide, 4096), "caller rollover order");
    });
    check("recorded_series_ownership", recorded_series_ownership);
#endif
    check("argument_windows", argument_windows);
    return errors ? 1 : 0;
}
