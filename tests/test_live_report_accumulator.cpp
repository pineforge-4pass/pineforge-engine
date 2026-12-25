// The lab compiles this unit against the previous tree first: the missing
// internal live_report.hpp is the expected first diagnostic.
#include "../src/live_report.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../runner/report.hpp"
#include "live_report_document_oracle.hpp"
#include "../runner/store.hpp"
#include "native_report_truth_fixture.hpp"

#include <cassert>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using namespace pineforge::live;
using namespace r4_test;

// Independent consumer: deliberately does not use apply_report_delta.
void merge(Json& into, const Json& fields) {
    if (fields.kind != Json::Kind::Object) { into = fields; return; }
    into.kind = Json::Kind::Object;
    for (const auto& item : fields.members) merge(into.members[item.first], item.second);
}
void apply(Json& into, const Json& delta) {
    merge(into, delta.at("fields"));
    for (const auto* name : {"ratios_as_of_input", "ratio_context"})
        if (const auto* value = delta.find(name)) into.members[name] = *value;
    for (const auto& item : delta.at("arrays").members) {
        auto& owner = item.first == "closed_trades" ? into : into.members["report"];
        auto& values = owner.members[item.first];
        const auto offset = item.second.at("offset").integer<std::size_t>();
        assert(offset <= values.items.size());
        values.kind = Json::Kind::Array;
        values.items.resize(offset);
        for (const auto& row : item.second.at("items").items) values.items.push_back(row);
    }
}

std::vector<Bar> tape(int count) {
    std::uint64_t seed = 0x243f6a8885a308d3ULL;
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        const double p = 95.003 + static_cast<double>(seed % 2101) * 0.0137;
        // Daily observations cross several civil months, including DST.
        bars.push_back({p, p + 0.31, p - 0.23, p + 0.019, 3.0,
                        1706659200000LL + static_cast<std::int64_t>(i) * 86400000LL});
    }
    return bars;
}

void rule(Host& host) {
    const int i = host.calculations - 1;
    // An extended quiet stretch, partial exits, both directions and an open
    // terminal lot. Every request is executed by the real native stream.
    if (i >= 64 && i < 93) return;
    if (i % 18 == 2) put(host, tx((i / 18) % 2 ? -2.0 : 2.0));
    if (i % 18 == 4 && host.physical_position().signed_units != 0.0) put(host, reduce(0.75));
    if (i % 18 == 8 && host.physical_position().signed_units != 0.0) put(host, flat());
}

struct ReportHost : Host {
    // The driver rows the host could still read at its last calculation.
    std::size_t driver_rows_seen = 0;
    std::size_t driver_rows() const {
        std::size_t rows = 0;
        for (const auto& event : native_events(0)) rows += event.kind == NativeEventKind::Driver;
        return rows;
    }
    std::size_t curve_points() const { return equity_curve_.size(); }
    void clear_report_mark() { range_end_trades_.clear(); }
    void mark_for_report() {
        range_end_trades_.clear();
        if (position_side_ == PositionSide::FLAT) return;
        // The bare host normally marks at stream_end. This fixture owns a
        // snapshot mark at every input, through the same production row
        // builder, so the source-free test also exercises real open-lot rows.
        NativeExecutionConsumer::bound(*this).append_open_position_report_rows(
            *this, bar_fill_price(current_bar_.close),
            last_equity_point() ? last_equity_point()->time_ms : current_bar_.timestamp,
            bar_index_, active_account_currency_fx());
    }
};

void counting_rule(Host& host) {
    rule(host);
    auto& report = static_cast<ReportHost&>(host);
    report.driver_rows_seen = report.driver_rows();
}

struct BatchReport {
    ReportC value{};
    explicit BatchReport(const BacktestEngine& engine) { engine.fill_report(&value); }
    ~BatchReport() { BacktestEngine::free_report(&value); }
    const pf_report_t& c() const { return *reinterpret_cast<const pf_report_t*>(&value); }
};

Json ratios(const Json& document) {
    const auto& equity = document.at("report").at("metrics").at("equity");
    Json result = Json::object({});
    for (const auto* key : {"sharpe_monthly", "sharpe_bar", "sortino_bar", "sortino_monthly"})
        result.members[key] = equity.at(key);
    return result;
}
void set_ratios(Json& document, const Json& values) {
    for (const auto& item : values.members)
        document.members["report"].members["metrics"].members["equity"].members[item.first] = item.second;
}

struct Result {
    report::LiveReportWork work;
    std::uint64_t batch_array_rows_returned = 0;
};

struct ExportLedger {
    std::string directory, path;
    std::unique_ptr<Ledger> ledger;
    explicit ExportLedger(bool enabled) {
        if (!enabled) return;
        directory = (std::filesystem::temp_directory_path() / "pineforge-ratio-export-XXXXXX").string();
        assert(mkdtemp(directory.data()));
        path = directory + "/report.sqlite3";
        ledger = std::make_unique<Ledger>(path, "seeded");
    }
    ~ExportLedger() {
        ledger.reset();
        if (!directory.empty()) std::filesystem::remove_all(directory);
    }
};

// `long_stream` reads `actual` the way the live runner reads a long stream:
// the curve for the ratios in the engine's scratch file, the points the reader
// has taken out of the engine's own vector, and the event record its spec
// declares (Full, as the v1 C configuration does) kept as `retention` asks.
// An empty `retention` is the runner without --native-event-retention:
// keep_live_event_window is not called (runner/main.cpp) and the spec's Full
// record stands. `reference` keeps all three in memory. Every assertion
// below, the state hash included, then compares the two at every input. The
// calculation of a long stream is a polling host (counting_rule): it reads
// native_events(0) at every bar and never acknowledges.
Result exercise(int inputs, std::uint64_t interval, const std::string& zone,
                bool final_in_update, bool exporting = false, bool reject_commits = false,
                bool long_stream = false,
                std::optional<NativeEventRetention> retention = NativeEventRetention::Window) {
    auto bars = tape(inputs + 3);
    auto config = l2_fixture::report_spec("live-report-fold");
    config.input_tf = "1D"; config.script_tf = "1D";
    config.report_policy = NativeReportPolicy::KernelRecorded;
    config.report_open_position_at_end = true;
    config.fee_value = 0.173;
    config.chart_timezone = zone;
    if (long_stream) config.event_retention = NativeEventRetention::Full;
    ReportHost actual, reference;
    if (long_stream) actual.calculation = reference.calculation = counting_rule;
    else actual.calculation = reference.calculation = rule;
    REQUIRE(actual.configure_native(config).status == NativeSetupStatus::Applied);
    REQUIRE(reference.configure_native(config).status == NativeSetupStatus::Applied);
    if (long_stream && retention) keep_live_event_window(actual, *retention);
    actual.set_broker_state_hash_recording(true);
    reference.set_broker_state_hash_recording(true);
    REQUIRE(actual.stream_begin(bars.data(), 3, "1D", "1D"));
    REQUIRE(reference.stream_begin(bars.data(), 3, "1D", "1D"));
    const auto reader = long_stream
        ? std::make_unique<LiveReportAccumulator>(interval, std::string{}, &actual)
        : std::make_unique<LiveReportAccumulator>(interval);
    auto& carried = *reader;
    ReportDeltas deltas(true), batch_deltas(true);
    ExportLedger stored(exporting);
    Json applied, last_ratios;
    pf_equity_stats_t last_ratio_values{};
    std::uint64_t as_of = 0, batch_rows = 0;
    bool closed = false, opened = false, partial = false, short_trade = false, monthly_finite = false;
    for (int i = 0; i <= inputs; ++i) {
        if (i) {
            actual.clear_report_mark();
            reference.clear_report_mark();
            REQUIRE(actual.stream_push_bar(bars[static_cast<std::size_t>(i + 2)]));
            REQUIRE(reference.stream_push_bar(bars[static_cast<std::size_t>(i + 2)]));
        }
        actual.mark_for_report();
        reference.mark_for_report();
        const auto before_hash = actual.stream_state_hash();
        const auto before = carried.work();
        auto patch = carried.update(actual, static_cast<std::uint64_t>(i),
                                    final_in_update && i == inputs);
        assert(actual.stream_state_hash() == before_hash);
        assert(actual.stream_state_hash() == reference.stream_state_hash());
        const auto work = carried.work();
        assert(work.fallback_report_reads == 0);
        // The reader has taken every point below the held one out of the engine.
        if (long_stream) assert(actual.curve_points() <= 1);
        BatchReport batch(reference);
        // Batch reads neither charge nor reset the carried path's counters.
        assert(std::memcmp(&work, &carried.work(), sizeof(work)) == 0);
        batch_rows += batch.value.trades_len + batch.value.equity_curve_len;
        const auto hash = actual.stream_state_hash();
        if (reject_commits) {
            const auto document_before = deltas.json();
            const auto visits_before = deltas.closed_trade_visits();
            bool attempted = false, refused = false;
            try {
                deltas.update(patch, "seeded", i, hash, [&](const std::string&) {
                    assert(!attempted);
                    attempted = true;
                    throw LedgerBudgetExceeded(0, 2, 1);
                });
            } catch (const LedgerBudgetExceeded& error) {
                refused = error.used == 0 && error.requested == 2 && error.limit == 1;
            }
            assert(attempted && refused);
            assert(deltas.json() == document_before);
            assert(deltas.closed_trade_visits() == visits_before);
            // Retry the same patch without re-advancing the accumulator. The
            // batch checks below detect changed offsets or scalar bookkeeping.
        }
        const auto bytes = deltas.update(patch, "seeded", i, hash);
        const double equity = batch_report_equity(batch.c(), reference);
        const auto expected_delta = batch_deltas.update(batch.c(), "seeded", i, hash, equity);
        assert(deltas.closed_trade_visits() == batch_deltas.closed_trade_visits());
        auto expected = native_report_document(batch.c(), "seeded", i, hash, equity);
        if (stored.ledger) {
            if (!i) stored.ledger->verify_report(0, bytes);
            else stored.ledger->commit_input(i - 1,
                Json::object({{"type", Json::string("time")},
                    {"ts", report_number(bars[static_cast<std::size_t>(i + 2)].timestamp)}}).dump(),
                hash, {}, bytes);
            auto exported_expected = expected;
            if (interval > 1) {
                exported_expected.members["ratios_as_of_input"] = report_number(i);
                exported_expected.members["ratio_context"] = Json::object({
                    {"chart_timezone", Json::string(zone)}});
            }
            assert(LedgerView(stored.path).report_json(i) == exported_expected.dump());
            assert(LedgerView(stored.path).report_json_full(i) == exported_expected.dump());
            // Export is read-only: the stored input payload remains the
            // interval delta, including its original ratio freshness marker.
            if (i) assert(stored.ledger->input(i - 1)->report_json == bytes);
        }
        const auto delta = parse_json(bytes);
        apply(applied, delta);
        const bool boundary = i == 0 || static_cast<std::uint64_t>(i) % interval == 0
            || (final_in_update && i == inputs);
        if (boundary) {
            last_ratios = ratios(expected);
            last_ratio_values = batch.value.metrics.equity;
            as_of = i;
        }
        auto expected_metrics = batch.value.metrics;
        auto& expected_equity = expected_metrics.equity;
        expected_equity.sharpe_monthly = last_ratio_values.sharpe_monthly;
        expected_equity.sortino_monthly = last_ratio_values.sortino_monthly;
        expected_equity.sharpe_bar = last_ratio_values.sharpe_bar;
        expected_equity.sortino_bar = last_ratio_values.sortino_bar;
        static_assert(sizeof(pf_metrics_t) == 768, "metric blocks have no padding");
        assert(std::memcmp(&patch.scalars.metrics, &expected_metrics, sizeof expected_metrics) == 0);
        if (interval == 1) {
            assert(bytes == expected_delta);
            assert(!delta.members.count("ratios_as_of_input"));
            assert(applied.dump() == expected.dump());
        } else {
            assert(delta.at("ratios_as_of_input").integer<std::uint64_t>() == as_of);
            assert(ratios(applied).dump() == last_ratios.dump());
            set_ratios(expected, last_ratios);
            expected.members["ratios_as_of_input"] = report_number(as_of);
            expected.members["ratio_context"] = Json::object({
                {"chart_timezone", Json::string(zone)}});
            assert(applied.dump() == expected.dump());
        }
        assert(deltas.json() == applied.dump());
        if (i) {
            // One input appends one equity point and at most a small number of
            // executions. The previous provisional rows may be revisited.
            assert(work.non_ratio_rows() - before.non_ratio_rows() < 100);
        }
        closed |= batch.value.metrics.all.num_trades > 0;
        for (int row = 0; row < batch.value.trades_len; ++row) {
            opened |= batch.value.trades[row].open_at_end != 0;
            partial |= !batch.value.trades[row].open_at_end && batch.value.trades[row].qty == 0.75;
            short_trade |= !batch.value.trades[row].is_long;
        }
        monthly_finite |= std::isfinite(batch.value.metrics.equity.sharpe_monthly);
    }
    assert(closed && opened && partial && short_trade);
    if (inputs >= 130) assert(monthly_finite);
    if (long_stream && (!retention || *retention == NativeEventRetention::Full)) {
        // The runner's default (no override) and an explicit full: the
        // polling host reads the whole run, as in 1.13.0 -- the Full
        // twin's record row for row -- and nothing is counted as dropped.
        const auto whole = reference.native_events(0);
        const auto kept = actual.native_events(0);
        assert(kept.size() == whole.size());
        for (std::size_t row = 0; row < kept.size(); ++row)
            assert(kept[row].ordinal == whole[row].ordinal && kept[row].kind == whole[row].kind);
        assert(actual.driver_rows_seen == reference.driver_rows_seen);
        for (const auto kind : {NativeEventKind::Command, NativeEventKind::Driver,
                                NativeEventKind::Account})
            assert(actual.native_events_dropped(kind) == 0);
    } else if (long_stream) {
        // Full keeps a row for every driver point; the window keeps none.
        assert(reference.driver_rows_seen > static_cast<std::size_t>(inputs));
        assert(actual.driver_rows_seen == 0);
        // No silent loss: what the window let go unread is counted, per kind,
        // exactly. The Full twin keeps the whole record and counts nothing;
        // the window's counts are the Full twin's rows of that kind that the
        // window no longer holds. The host never acknowledges, so every
        // command the window retired is counted too.
        std::size_t full_rows[3] = {0, 0, 0}, kept_rows[3] = {0, 0, 0};
        for (const auto& event : reference.native_events(0))
            ++full_rows[static_cast<std::size_t>(event.kind)];
        for (const auto& event : actual.native_events(0))
            ++kept_rows[static_cast<std::size_t>(event.kind)];
        for (const auto kind : {NativeEventKind::Command, NativeEventKind::Driver,
                                NativeEventKind::Account}) {
            const auto k = static_cast<std::size_t>(kind);
            assert(reference.native_events_dropped(kind) == 0);
            assert(actual.native_events_dropped(kind) == full_rows[k] - kept_rows[k]);
        }
        assert(actual.native_events_dropped(NativeEventKind::Driver) > 0);
        assert(actual.native_events_dropped(NativeEventKind::Command) > 0);
    }
    // An EOF discovered after the input update must still refresh the final
    // cumulative result, with no duplicate replay at an existing boundary.
    const auto final_patch = carried.update(actual, inputs, true);
    const auto final_delta = parse_json(deltas.update(final_patch, "seeded", inputs,
                                                     actual.stream_state_hash()));
    apply(applied, final_delta);
    BatchReport final_batch(reference);
    auto expected = native_report_document(final_batch.c(), "seeded", inputs, actual.stream_state_hash(),
                                           batch_report_equity(final_batch.c(), reference));
    if (interval > 1) {
        expected.members["ratios_as_of_input"] = report_number(inputs);
        expected.members["ratio_context"] = Json::object({
            {"chart_timezone", Json::string(zone)}});
    }
    assert(applied.dump() == expected.dump());
    assert(deltas.json() == expected.dump());
    const auto input_count = static_cast<std::uint64_t>(inputs);
    assert(carried.work().ratio_recomputations
        == input_count / interval + (input_count % interval != 0));
    assert(carried.work().warmup_ratio_recomputations == 1);
    if (long_stream && interval == 1) {
        // The whole-report fallback after points were released: stream_end
        // leaves the realtime phase (NativeExecutionConsumer::stream_end sets
        // StreamPhase::IDLE), so the next read is not the realtime route and
        // goes through fallback(), which must put the released prefix back in
        // front of the engine's curve before the whole report is read.
        assert(actual.curve_points() <= 1 && reference.curve_points() > 1);
        REQUIRE(actual.stream_end());
        REQUIRE(reference.stream_end());
        assert(!actual.stream_is_realtime());
        const auto reads = carried.work().fallback_report_reads;
        const auto ended = carried.update(actual, inputs, true);
        assert(carried.work().fallback_report_reads == reads + 1);
        assert(actual.curve_points() == reference.curve_points());
        const auto ended_hash = actual.stream_state_hash();
        assert(ended_hash == reference.stream_state_hash());
        deltas.update(ended, "seeded", inputs, ended_hash);
        BatchReport ended_batch(reference);
        assert(deltas.json()
            == native_report_document(ended_batch.c(), "seeded", inputs, ended_hash,
                                      batch_report_equity(ended_batch.c(), reference)).dump());
    }
    return {carried.work(), batch_rows};
}

// With both report settings on, or with neither.
void last_fill_with_open_units(bool settings) {
    auto config = l2_fixture::report_spec("live-last-fill");
    config.report_policy = NativeReportPolicy::KernelRecorded;
    config.report_every_look = config.report_entry_fee_when_paid = settings;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(2));
        if (h.calculations == 2) put(h, reduce(1));
    };
    REQUIRE(host.configure_native(config).status == NativeSetupStatus::Applied);
    const Bar warmup[] = {{100, 100, 100, 100, 1, T},
                          {100, 100, 100, 100, 1, T + 60000}};
    REQUIRE(host.stream_begin(warmup, 2, "1", "1"));
    LiveReportAccumulator carried(7);
    ReportDeltas patches(true), full(true);
    patches.update(carried.update(host, 0), "live", 0, host.stream_state_hash());
    full.update(BatchReport(host).c(), "live", 0, host.stream_state_hash());

    REQUIRE(host.stream_push_bar({105, 109, 104, 108, 1, T + 120000}));
    const auto patch = carried.update(host, 1);
    REQUIRE(patch.interval_ratios && patch.ratios_as_of_input == 0);
    patches.update(patch, "live", 1, host.stream_state_hash());
    full.update(BatchReport(host).c(), "live", 1, host.stream_state_hash());
    // Sell one at 105: 5 - its fee of 2 - half the entry's fee of 2 = 2.
    // The other unit earns 8 at the close of 108; its half waits for its sale.
    // expectation corrected: 10006 -> 10010, 5 -> 8 and 10009 -> 10010, because
    // a program's point stands at the bar's close (docs/pages/metrics.md, "The
    // equity curve samples initial_capital + net_profit + open_profit") and the
    // document shows the last point (runner/README.md, "Cumulative reports").
    // Where the fee counts when it is paid, the waiting half of 1 is off already.
    const double equity = settings ? 10009 : 10010;
    for (const auto* route : {&full, &patches}) {
        const auto doc = parse_json(route->json());
        const auto& curve = doc.at("report").at("equity_curve").items;
        REQUIRE(curve.size() == 3);
        CHECK(curve.back().at("equity").real() == equity);
        CHECK(curve.back().at("open_profit").real() == 8);
        CHECK(doc.at("equity").real() == equity);
        CHECK(doc.at("open_profit").real() == 8);
    }
}

void account_between_samples(bool settings) {
    auto config = l2_fixture::report_spec("live-account");
    config.report_policy = NativeReportPolicy::KernelRecorded;
    config.report_every_look = config.report_entry_fee_when_paid = settings;
    config.initial_capital = 1000;
    config.account_fx = 2;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(2));
        if (h.calculations == 3) {
            auto sell = flat();
            sell.trigger = no::Stop{99};
            put(h, sell);
        }
    };
    REQUIRE(host.configure_native(config).status == NativeSetupStatus::Applied);
    const Bar warmup[] = {{100, 100, 100, 100, 1, T},
                          {100, 100, 100, 100, 1, T + 60000},
                          {102, 102, 102, 102, 1, T + 120000}};
    REQUIRE(host.stream_begin(warmup, 3, "1", "1"));
    LiveReportAccumulator carried;
    ReportDeltas documents(true);
    // Two units bought at 100 earn 2 * 2 * 2 at 102; the entry's fee waits for
    // the sale. Between two samples the document keeps the last point.
    // expectation corrected: 1006 -> 1008, and the document's account 1002/4
    // and 992/0 -> 1008/8, because a program's document shows its last point
    // (runner/README.md, "Cumulative reports").
    // With both settings the document follows the price: 1000 - 2 + 8, then
    // 1000 - 2 + 4 at 101, and 1000 - 4 - 2 - 2 once both are sold at 99.
    const auto check = [&](std::uint64_t cursor, double live_equity, double live_open) {
        const double equity = settings ? live_equity : 1008, open = settings ? live_open : 8;
        const BatchReport snapshot(host);
        CHECK(snapshot.c().metrics.equity.open_pl == open);
        documents.update(carried.update(host, cursor), "live", cursor, host.stream_state_hash());
        const auto doc = parse_json(documents.full_json());
        CHECK(doc.at("report").at("metrics").at("equity").at("open_pl").real() == open);
        CHECK(doc.at("open_profit").real() == open);
        CHECK(doc.at("equity").real() == equity);
        const auto& points = doc.at("report").at("equity_curve").items;
        REQUIRE(points.size() == 3);
        CHECK(points.back().at("equity").real() == (settings ? 1006 : 1008));
        CHECK(points.back().at("open_profit").real() == 8);
    };
    check(0, 1006, 8);
    REQUIRE(host.stream_push_tick({T + 180000, 1, 102, 1}));
    REQUIRE(host.stream_push_tick({T + 180001, 2, 101, 1}));
    check(1, 1002, 4);
    REQUIRE(host.stream_push_tick({T + 180002, 3, 99, 1}));
    REQUIRE(host.rows().size() == 1);
    check(2, 992, 0);
    CHECK(host.calculations == 3);
    CHECK(carried.work().fallback_report_reads == 0);
    REQUIRE(host.stream_end());
    check(3, 992, 0);
    CHECK(carried.work().fallback_report_reads == 1);
}

void finished_account_rounding() {
    constexpr double balance = 9007199254740992.0; // First double with a spacing of two.
    auto config = l2_fixture::report_spec("live-account-rounding");
    config.report_policy = NativeReportPolicy::KernelRecorded;
    config.report_open_position_at_end = true;
    config.initial_capital = balance - 1;
    config.fee_value = 0;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(2));
        if (h.calculations == 2) put(h, reduce(1));
    };
    REQUIRE(host.configure_native(config).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, 100, 100, 100, 1, T + 60000},
                        {101, 102, 101, 102, 1, T + 120000}};
    REQUIRE(host.stream_begin(bars, 3, "1", "1"));
    REQUIRE(host.stream_end());
    LiveReportAccumulator carried;
    ReportDeltas documents(true);
    documents.update(carried.update(host, 0), "finished", 0, host.stream_state_hash());
    const auto doc = parse_json(documents.full_json());
    const auto& point = doc.at("report").at("equity_curve").items.back();
    // Selling one earns one, and the other unit's gain of two at the close is
    // exactly representable.
    // expectation corrected: balance and 1 -> balance + 2 and 2, because a
    // program's point stands at the bar's close (docs/pages/metrics.md).
    CHECK(point.at("equity").real() == balance + 2);
    CHECK(point.at("open_profit").real() == 2);
    CHECK(doc.at("equity").real() == balance + 2);
    CHECK(doc.at("open_profit").real() == 2);
}

void exactness() {
    finished_account_rounding();
    for (const bool settings : {false, true}) {
        account_between_samples(settings);
        last_fill_with_open_units(settings);
    }
    for (const auto* zone : {"UTC", "America/New_York"}) {
        exercise(131, 1, zone, true);
        exercise(131, 7, zone, true);
        exercise(131, 7, zone, false);
        exercise(133, 7, zone, true);
        exercise(31, 500, zone, false);
        exercise(31, std::numeric_limits<std::uint64_t>::max(), zone, false);
        exercise(131, 1, zone, true, false, false, true);
        exercise(131, 1, zone, true, false, false, true, NativeEventRetention::Full);
        exercise(131, 1, zone, true, false, false, true, std::nullopt);
        exercise(133, 7, zone, false, false, false, true);
    }
    bool refused = false;
    try { LiveReportAccumulator invalid(0); }
    catch (const std::invalid_argument&) { refused = true; }
    assert(refused);
}

struct TailHost : Host {
    void name(const std::string& value) { intern_trace_name(value); }
    void replace_held(double equity, double open_profit) {
        auto* const held = last_equity_point();
        assert(held);
        held->equity = equity;
        held->open_profit = open_profit;
    }
    void present_report(ReportC* out) const override {
        if (!out->equity_curve_len) return;
        auto& tail = out->equity_curve[out->equity_curve_len - 1];
        tail.equity -= 0.137;
        tail.open_profit = 0.0;
        // Presentation can put the provisional observation in another civil
        // month. It must not enter the next update's immutable prefix.
        tail.time_ms += 32LL * 86400000LL;
    }
};

void replacement_tails(std::uint64_t interval = 1) {
    const auto bars = tape(12);
    auto config = l2_fixture::report_spec("live-report-replacements");
    config.input_tf = config.script_tf = "1D";
    config.report_policy = NativeReportPolicy::KernelRecorded;
    if (interval > 1) config.chart_timezone = "America/New_York";
    TailHost actual, reference;
    REQUIRE(actual.configure_native(config).status == NativeSetupStatus::Applied);
    REQUIRE(reference.configure_native(config).status == NativeSetupStatus::Applied);
    REQUIRE(actual.stream_begin(bars.data(), 3, "1D", "1D"));
    REQUIRE(reference.stream_begin(bars.data(), 3, "1D", "1D"));
    LiveReportAccumulator carried(interval);
    ReportDeltas deltas(true), expected_deltas(true);
    Json last_ratios;
    std::uint64_t as_of = 0;
    bool finite_boundary = false;
    int next_bar = 3;
    for (std::uint64_t i = 0; i < 16; ++i) {
        if (i == 0 || i == 4) {
            actual.name(std::to_string(i));
            reference.name(std::to_string(i));
        }
        // Alternate a real appended observation with an in-place raw-tail
        // replacement and no new point. Repeated reads themselves also stay exact.
        if (i % 2 && next_bar < static_cast<int>(bars.size())) {
            REQUIRE(actual.stream_push_bar(bars[static_cast<std::size_t>(next_bar)]));
            REQUIRE(reference.stream_push_bar(bars[static_cast<std::size_t>(next_bar++)]));
        }
        if (i && i % 2 == 0) {
            const auto value = 10000.0 + static_cast<double>(i % 7) * 1.173;
            actual.replace_held(value, 0.31 * static_cast<double>(i));
            reference.replace_held(value, 0.31 * static_cast<double>(i));
        }
        const auto before = carried.work();
        const auto patch = carried.update(actual, i);
        BatchReport batch(reference);
        const auto hash = actual.stream_state_hash();
        const double equity = batch_report_equity(batch.c(), reference);
        auto expected = native_report_document(batch.c(), "replaced", i, hash, equity);
        if (interval == 1) {
            assert(deltas.update(patch, "replaced", i, hash)
                == expected_deltas.update(batch.c(), "replaced", i, hash, equity));
        } else {
            // The independent batch report stages the whole raw curve and
            // presents only its current tail, even after deferred boundaries.
            if (i % interval == 0) {
                last_ratios = ratios(expected);
                as_of = i;
                finite_boundary |= i != 0 && std::isfinite(batch.value.metrics.equity.sharpe_bar);
            }
            set_ratios(expected, last_ratios);
            expected.members["ratios_as_of_input"] = report_number(as_of);
            expected.members["ratio_context"] = Json::object({
                {"chart_timezone", Json::string(config.chart_timezone)}});
            deltas.update(patch, "replaced", i, hash);
            assert(patch.ratios_as_of_input == as_of);
            assert(carried.work().ratio_points_supplied - before.ratio_points_supplied
                <= patch.equity.rows.size() + 1);
        }
        assert(deltas.json() == expected.dump());
    }
    assert(carried.work().fallback_report_reads == 0);
    if (interval > 1) {
        assert(finite_boundary);
        // Refresh the skipped final boundary at the same cursor, then repeat
        // it: the held tail must not accumulate presentation or recomputation.
        BatchReport batch(reference);
        const auto hash = actual.stream_state_hash();
        auto expected = native_report_document(batch.c(), "replaced", 15, hash,
                                               batch_report_equity(batch.c(), reference));
        expected.members["ratios_as_of_input"] = report_number(15);
        expected.members["ratio_context"] = Json::object({
            {"chart_timezone", Json::string(config.chart_timezone)}});
        const auto refreshed = carried.update(actual, 15, true);
        deltas.update(refreshed, "replaced", 15, hash);
        assert(deltas.json() == expected.dump());
        const auto recomputations = carried.work().ratio_recomputations;
        const auto repeated = carried.update(actual, 15, true);
        deltas.update(repeated, "replaced", 15, hash);
        assert(deltas.json() == expected.dump());
        assert(carried.work().ratio_recomputations == recomputations);
    }
    // HostRecorded has no equity observations: all zero-length patches and
    // batch NaN rules still need to serialize exactly.
    Host empty;
    config.report_policy = NativeReportPolicy::HostRecorded;
    REQUIRE(empty.configure_native(config).status == NativeSetupStatus::Applied);
    REQUIRE(empty.stream_begin(bars.data(), 3, "1D", "1D"));
    LiveReportAccumulator empty_carried;
    ReportDeltas empty_deltas(true);
    const auto patch = empty_carried.update(empty, 0);
    BatchReport batch(empty);
    empty_deltas.update(patch, "empty", 0, empty.stream_state_hash());
    assert(empty_deltas.json()
        == native_report_document(batch.c(), "empty", 0, empty.stream_state_hash(),
                                  batch_report_equity(batch.c(), empty)).dump());
}

void growth() {
    for (const auto interval : {std::uint64_t{1}, std::uint64_t{7}}) {
        const auto small = exercise(32, interval, "UTC", true);
        const auto large = exercise(320, interval, "UTC", true);
        assert(small.work.non_ratio_rows() > 0);
        assert(large.work.non_ratio_rows() < 12 * small.work.non_ratio_rows());
        // This is the independent batch output's array cardinality, not an
        // operation counter. Batch counts are also covered by byte equality.
        assert(large.batch_array_rows_returned > 20 * small.batch_array_rows_returned);
    }
}
}

int main(int argc, char** argv) {
    assert(argc == 2);
    if (std::string(argv[1]) == "equivalence") {
        exactness();
        replacement_tails();
        replacement_tails(7);
    }
    else if (std::string(argv[1]) == "commit-retry") {
        exercise(32, 1, "UTC", true, false, true);
        exercise(32, 3, "UTC", true, false, true);
    }
    else if (std::string(argv[1]) == "export") {
        exercise(131, 7, "America/New_York", false, true);
        exercise(31, 1, "UTC", true, true);
    }
    else { assert(std::string(argv[1]) == "growth"); growth(); }
    std::cout << "live report accumulator: " << argv[1] << '\n';
    return r4_test::failures ? 1 : 0;
}
