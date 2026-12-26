#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "cache_policy_validation.hpp"
#include "setting_edits.hpp"
#include "timezone.hpp"
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/execution_consumer.hpp>
#include <pineforge/native_host.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <stdexcept>
#include <limits>
#include <utility>
#include <unistd.h>

namespace pineforge {
CacheCapacity CacheDefaults::platform_command_pages() noexcept {
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (page_size <= 0 || static_cast<unsigned long>(page_size) > 64 * 1024)
        return {};
    const auto page = static_cast<std::size_t>(page_size);
    return lines(page, 64 * 1024 / page);
}

inline namespace engine_script_run_v23 {

namespace {
// The stores that share one total: the size of each and its smallest share.
// The split below and the plan before a run read this one table.
struct StoreTable {
    using Field = std::pair<std::size_t*, std::size_t>;
    StoreTable(detail::MemoryPlan& plan, CacheDefaults& c, const std::array<bool, 64>& named);

    std::array<Field, detail::StoreMemory::count> fields{}; // they point at the arguments
    std::size_t minimum = 2 * TradeLedger::kResidentRows * TradeLedger::kRecordBytes;
    std::size_t sum = minimum; // every size together
    bool overflow = false;
};

StoreTable::StoreTable(
        detail::MemoryPlan& plan, CacheDefaults& c, const std::array<bool, 64>& named) {
    using detail::Store;
    auto& n = plan.native;
    auto& l = plan.link;
    auto& t = plan.trade;
    if (!c.ledger_rows.automatic()) c.ledger_cache_max_bytes = c.ledger_rows.capacity_bytes;
    const auto add = [&](Store store, std::size_t& bytes, std::size_t floor = 0) {
        fields[static_cast<unsigned>(store)] = {&bytes, floor};
    };
    add(Store::ledger, c.ledger_cache_max_bytes);
    add(Store::roots, c.successor_root_pages.capacity_bytes);
    add(Store::receipts, c.receipt_tail_pages.capacity_bytes);
    add(Store::segments, c.chain_segment_pages.capacity_bytes);
    add(Store::equity, c.equity_curve_pages.capacity_bytes);
    add(Store::history, c.ta_history_pages.capacity_bytes);
    add(Store::calendar, c.feed_calendar_pages.capacity_bytes);
    add(Store::recorded, c.recorded_series_pages.capacity_bytes);
    add(Store::orders, c.order_cache_bytes);
    add(Store::names, c.name_cache_bytes);
    add(Store::matches, c.match_cache_bytes);
    add(Store::output, c.output_cache_bytes);
    add(Store::lots, c.lot_cache_bytes);
    add(Store::materialized, c.materialized_cache_bytes);
    add(Store::fill, t.fill_bar_pages.capacity_bytes);
    add(Store::opening, t.opening_pages.capacity_bytes);
    add(Store::report, t.report_trade_pages.capacity_bytes);
    add(Store::events, n.event_cache_bytes, detail::StoreMemory::journal_minimum);
    add(Store::match, n.match_cache_bytes);
    add(Store::order, n.order_cache_bytes);
    add(Store::subscriptions, n.subscription_cache_bytes);
    add(Store::spans, n.calendar_cache_bytes);
    add(Store::diagnostics, n.diagnostic_cache_bytes);
    add(Store::feeds, n.feed_cache_bytes);
    add(Store::ticks, n.tick_chunk_bytes);
    add(Store::snapshots, n.snapshot_window_bytes);
    add(Store::points, n.output_chunk_bytes);
    add(Store::requests, n.request_window_bytes);
    add(Store::instruments, n.feed_window_bytes);
    add(Store::sites, n.site_window_bytes);
    add(Store::delivery, n.delivery_window_bytes);
    add(Store::days, n.calendar_window_bytes);
    add(Store::notes, l.note_window_bytes);
    add(Store::definitions, l.order_window_bytes);
    add(Store::settlement, l.settlement_window_bytes);
    add(Store::inputs, l.input_window_bytes);
    add(Store::rates, l.fx_window_bytes);
    add(Store::intent, l.intent_window_bytes);
    add(Store::partitions, l.partition_cache_bytes);
    add(Store::script, plan.script.resident_bytes, detail::script_store_minimum);
    add(Store::pages, plan.pages, detail::ScratchRun::page_bytes + 32);
    add(Store::rows, plan.rows);

    plan.limits[static_cast<unsigned>(Store::descriptors)] = minimum;
    constexpr auto most = std::numeric_limits<std::size_t>::max();
    for (std::size_t i = 0; i < fields.size(); ++i) {
        auto& [value, floor] = fields[i];
        if (!value) continue;
        sum = *value > most - sum ? most : sum + *value;
        // Descriptor keys 2..11 and 19 are retired. The first store has key 1, and
        // those behind it have the keys from 12 on, in declaration order.
        const auto key = i ? i + 11 : 1;
        if (key <= PF_CACHE_KIND_RECORDED_SERIES_PAGES && named[key]) {
            floor = plan.limits[i] = *value;
            value = nullptr;
        }
        if (floor > most - minimum) overflow = true;
        else minimum += floor;
    }
}

// Split only after descriptor validation. An explicit zero is a reservation
// of zero, not a request for a default. Retired kinds have no storage.
std::unique_ptr<detail::MemoryPlan> distribute_memory(
        const pf_cache_policy_v1* descriptor, CacheDefaults& c, std::array<bool, 64>& named) {
    if (!descriptor) return {};
    std::size_t total = 0;
    for (std::size_t i = 0; i < descriptor->entry_count; ++i) {
        const auto& entry = descriptor->entries[i];
        named[entry.kind] = true;
        if (entry.kind == PF_CACHE_KIND_TOTAL_MEMORY) total = entry.capacity_bytes;
    }
    if (!named[PF_CACHE_KIND_TOTAL_MEMORY]) return {};

    using detail::Store;
    auto plan = std::make_unique<detail::MemoryPlan>();
    plan->total = total;
    // The original numeric default includes the shared page pool.
    if (!named[PF_CACHE_KIND_TA_HISTORY_PAGES])
        c.ta_history_pages.capacity_bytes = CacheDefaults::default_history_owner_bytes;
    StoreTable table(*plan, c, named);
    const auto& fields = table.fields;
    const auto minimum = table.minimum;
    if (table.overflow)
        detail::reject_cache_policy("value_above_maximum", "combined cache sizes overflow");
    if (total < minimum)
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", "cache_policy"}, {"reason", "value_below_minimum"},
             {"minimum_bytes", std::to_string(minimum)}}, "total memory below required bytes");
    // Equal shares, the smallest store first: none passes its default, and what a small one
    // leaves goes to the others. By default size the series history would get next to nothing
    // beside order stores that most runs hardly fill, and it is read on every bar.
    std::array<std::pair<std::size_t, std::size_t>, detail::StoreMemory::count> wants{};
    std::size_t stores = 0;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto& [value, floor] = fields[i];
        if (value) wants[stores++] = {std::max(*value, floor) - floor, i};
    }
    std::sort(wants.begin(), wants.begin() + stores);
    auto& remaining = plan->unused = plan->above_minimum = total - minimum;
    for (std::size_t at = 0; at < stores; ++at) {
        const auto [want, i] = wants[at];
        const auto share = std::min(want, remaining / (stores - at));
        remaining -= share;
        plan->limits[i] = *fields[i].first = fields[i].second + share;
    }
    plan->limits[static_cast<unsigned>(Store::journal)] = detail::StoreMemory::journal_minimum;
    plan->limits[static_cast<unsigned>(Store::events)] -= detail::StoreMemory::journal_minimum;
    return plan;
}

WindowCacheCapacity numeric_window_capacity(
        CacheCapacity capacity, const ScratchIoPolicy& scratch_io_policy) noexcept {
    if (capacity.capacity_bytes == std::numeric_limits<std::size_t>::max())
        return {WindowCacheCapacity::kKeepResident, scratch_io_policy};
    return {capacity.lines(1024 * sizeof(double)), scratch_io_policy};
}
}

StrategyHandle::~StrategyHandle() = default;

IExecutionConsumer& BacktestEngine::execution_consumer() {
    if (!execution_consumer_slot_.ptr) {
        execution_consumer_slot_.ptr = make_native_execution_consumer();
    }
    return as_native_consumer(*execution_consumer_slot_.ptr);
}

const IExecutionConsumer& BacktestEngine::execution_consumer() const {
    if (!execution_consumer_slot_.ptr) {
        execution_consumer_slot_.ptr = make_native_execution_consumer();
    }
    return as_native_consumer(*execution_consumer_slot_.ptr);
}

bool BacktestEngine::native_bound() const {
    return true;
}

int BacktestEngine::execution_contract() const {
    return 2;
}

void BacktestEngine::guard_native_mutation(const char* operation) {
    execution_consumer().refuse_source_mutation(operation);
}

SettingEdits* BacktestEngine::pending_settings() {
    return as_native_consumer(execution_consumer()).pending_settings();
}

void BacktestEngine::set_syminfo_metadata(const std::string& key, double value) {
    guard_native_mutation("set_syminfo_metadata");
    write_setting("instrument_metadata", std::bind(&BacktestEngine::install_instrument_metadata,
                  this, std::placeholders::_1, std::placeholders::_2), key, value);
}

void BacktestEngine::install_instrument_metadata(const std::string& key, double value) {
    syminfo_metadata_[key] = value;
    if (detail::input_code(key) == DiagnosticCode::price_grid) supplied_symbol_facts_.mintick = true;
    if (key == "pointvalue") supplied_symbol_facts_.pointvalue = true;
    // Metadata is per-handle. An explicit qty_step (including zero/invalid)
    // wins in either setter order; otherwise retain the last valid mincontract.
    if (key == "qty_step"
        || (key == "mincontract" && std::isfinite(value) && value > 0.0
            && syminfo_metadata_.find("qty_step") == syminfo_metadata_.end())) {
        qty_step_ = (std::isfinite(value) && value > 0.0) ? value : 0.0;
        syminfo_.qty_step = qty_step_;
    }
    if (key == "account_currency_fx") {
        // The rule of set_account_currency_fx_scalar: valid marks it supplied.
        (void)install_account_currency_fx_scalar(value);
    }
}

bool BacktestEngine::write_input(const std::string& key, const std::string& value) {
    guard_native_mutation("set_input");
    return write_setting("set_input", [this](const auto& k, const auto& v) {
        auto& stored = inputs_[k];
        stored = v;
        return stored == v;
    }, key, value);
}

void BacktestEngine::clear_inputs() {
    guard_native_mutation("clear_inputs");
    write_setting("clear_inputs", [this] { inputs_.clear(); });
}

void BacktestEngine::set_trade_start_time(int64_t timestamp_ms) {
    guard_native_mutation("set_trade_start_time");
    assign_setting("trade_start_time", trade_start_time_, timestamp_ms);
}

void BacktestEngine::set_chart_timezone(const std::string& tz) {
    guard_native_mutation("set_chart_timezone");
    assign_setting("chart_timezone", chart_timezone_, tz);
}

void BacktestEngine::set_syminfo_timezone(const std::string& tz) {
    guard_native_mutation("set_syminfo_timezone");
    assign_symbol_fact("instrument_timezone", syminfo_.timezone, tz, supplied_symbol_facts_.timezone);
}

void BacktestEngine::set_syminfo_session(const std::string& s) {
    guard_native_mutation("set_syminfo_session");
    assign_symbol_fact("session", syminfo_.session, s, supplied_symbol_facts_.session);
}

void BacktestEngine::set_syminfo_type(const std::string& t) {
    guard_native_mutation("set_syminfo_type");
    if (!t.empty()) assign_setting("instrument_type", syminfo_.type, t);
}

bool BacktestEngine::set_syminfo_string(const std::string& key, const std::string& value) {
    guard_native_mutation("set_syminfo_string");
    if (value.empty()) return false;
    if (key == "session_kind" && value != "regular" && value != "extended") return false;
    const auto [text, setting] = detail::symbol_text(key);
    if (text) {
        if (text == &SymInfo::session) set_syminfo_session(value);
        else if (text == &SymInfo::timezone) set_syminfo_timezone(value);
        else if (text == &SymInfo::currency)
            assign_symbol_fact(setting, syminfo_.*text, value, supplied_symbol_facts_.currency);
        else if (text == &SymInfo::session_kind)
            assign_symbol_fact(setting, syminfo_.*text, value, supplied_symbol_facts_.session_kind);
        else assign_setting(setting, syminfo_.*text, value);
        return true;
    }
    // A number or a list of the record has a setter of its own.
    for (const char* other : {"mintick", "pointvalue", "qty_step", "session_corrections",
                              "session_holidays"})
        if (key == other) return false;
    return set_host_symbol_string(key, value);
}

bool BacktestEngine::add_session_correction(std::int32_t date, const char* session) {
    guard_native_mutation("add_session_correction");
    if (!session || !valid_session_date(date)) return false;
    write_setting({"session_correction", 0}, [this](std::int32_t day, const std::string& hours) {
        syminfo_.session_corrections.emplace_back(day, hours);
        take_days_off(syminfo_.session_corrections, syminfo_.session_holidays);
    }, date, std::string(session));
    return true;
}

bool BacktestEngine::add_session_holiday(std::int32_t date) {
    guard_native_mutation("add_session_holiday");
    if (!valid_session_date(date)) return false;
    write_setting({"session_holiday", 0}, [this](std::int32_t day) {
        syminfo_.session_holidays.push_back(day);
    }, date);
    return true;
}

void BacktestEngine::set_syminfo_mintick(double m) {
    guard_native_mutation("set_syminfo_mintick");
    if (!(m > 0.0))
        throw coded<std::invalid_argument>(RunFailureCode::symbol_metadata_rejected,
            {{"field", "price_tick"}},
            "price tick must be positive, got " + std::to_string(m));
    assign_symbol_fact("mintick", syminfo_.mintick, m, supplied_symbol_facts_.mintick);
}

void BacktestEngine::refuse_price_tick_table(const std::string& why) {
    throw coded<std::invalid_argument>(RunFailureCode::symbol_metadata_rejected,
        {{"field", "price_tick_table"}}, "price tick table: " + why);
}

void BacktestEngine::set_price_tick_table(const double* thresholds, const double* ticks,
                                          int threshold_count) {
    guard_native_mutation("set_price_tick_table");
    if (threshold_count == 0) {
        assign_setting("tick_table", syminfo_.tick_table, PriceTickTable{});
        return;
    }
    if (threshold_count < 0)
        refuse_price_tick_table("the threshold count must not be negative, got "
                                + std::to_string(threshold_count));
    if (thresholds == nullptr || ticks == nullptr)
        refuse_price_tick_table("the thresholds and the ticks must both be given");
    for (int i = 0; i <= threshold_count; ++i) {
        if (!std::isfinite(ticks[i]) || !(ticks[i] > 0.0))
            refuse_price_tick_table("tick " + std::to_string(i + 1)
                                    + " must be positive and finite, got "
                                    + std::to_string(ticks[i]));
    }
    for (int i = 0; i < threshold_count; ++i) {
        if (!std::isfinite(thresholds[i]) || !(thresholds[i] > 0.0))
            refuse_price_tick_table("threshold " + std::to_string(i + 1)
                                    + " must be positive and finite, got "
                                    + std::to_string(thresholds[i]));
        if (i > 0 && !(thresholds[i] > thresholds[i - 1]))
            refuse_price_tick_table("threshold " + std::to_string(i + 1)
                                    + " must be above threshold " + std::to_string(i)
                                    + ", got " + std::to_string(thresholds[i]));
    }
    PriceTickTable table;
    table.thresholds.assign(thresholds, thresholds + threshold_count);
    table.ticks.assign(ticks, ticks + threshold_count + 1);
    assign_setting("tick_table", syminfo_.tick_table, std::move(table));
}

void BacktestEngine::set_syminfo_pointvalue(double pv) {
    guard_native_mutation("set_syminfo_pointvalue");
    if (!(pv > 0.0))
        throw coded<std::invalid_argument>(RunFailureCode::symbol_metadata_rejected,
            {{"field", "point_value"}},
            "point value must be positive, got " + std::to_string(pv));
    assign_symbol_fact("pointvalue", syminfo_.pointvalue, pv, supplied_symbol_facts_.pointvalue);
}

void BacktestEngine::set_path_order(int mode) {
    guard_native_mutation("set_path_order");
    if (mode < 0 || mode > 2)
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", "path_order"}, {"reason", "invalid_enum_option"}},
            "path_order must be 0, 1 or 2, got " + std::to_string(mode));
    assign_setting("path_order", path_order_mode_, mode);
}

void BacktestEngine::set_broker_state_hash_recording(bool on) {
    guard_native_mutation("set_broker_state_hash_recording");
    assign_setting("broker_state_hash_recording", broker_state_hash_recording_, on);
}

void BacktestEngine::set_magnifier_volume_weighted(bool on) {
    guard_native_mutation("set_magnifier_volume_weighted");
    assign_setting("magnifier_volume_weighted", magnifier_volume_weighted_, on);
}

void BacktestEngine::set_trace_enabled(bool on) {
    guard_native_mutation("set_trace_enabled");
    assign_setting("trace", trace_enabled_, on);
}

void BacktestEngine::set_cache_policy(const CacheDefaults& policy) {
    if (report_sink_setter_status() != 0)
        detail::reject_cache_policy("frozen", "cache policy is frozen for the current run");
    (void)CacheDefaults::ledger_cache_rows(policy.ledger_rows);
    as_native_consumer(execution_consumer()).set_cache_policy_config(policy);
}

int BacktestEngine::set_cache_policy_v1(const pf_cache_policy_v1* descriptor) {
    if (report_sink_setter_status() != 0)
        detail::reject_cache_policy("frozen", "cache policy is frozen for the current run");
    static constexpr std::array<detail::CachePolicyField, 19> fields{{
        {PF_CACHE_KIND_LEDGER_CACHE, &CacheDefaults::ledger_rows},
        {PF_CACHE_KIND_TRADE_PAGES, &CacheDefaults::trade_pages},
        {PF_CACHE_KIND_DEPENDENCY_PAGES, &CacheDefaults::dependency_pages},
        {PF_CACHE_KIND_EXIT_PAGES, &CacheDefaults::exit_pages},
        {PF_CACHE_KIND_BOOK_PAGES, &CacheDefaults::book_pages},
        {PF_CACHE_KIND_RETAINED_SEQUENCE_PAGES, &CacheDefaults::retained_sequence_pages},
        {PF_CACHE_KIND_COHORT_ID_PAGES, &CacheDefaults::cohort_id_pages},
        {PF_CACHE_KIND_EXIT_RANK_PAGES, &CacheDefaults::exit_rank_pages},
        {PF_CACHE_KIND_ERASED_MINIMA_PAGES, &CacheDefaults::erased_minima_pages},
        {PF_CACHE_KIND_CONSUMED_CYCLE_PAGES, &CacheDefaults::consumed_cycle_pages},
        {PF_CACHE_KIND_POSITION_TAIL_PAGES, &CacheDefaults::position_tail_pages},
        {PF_CACHE_KIND_SUCCESSOR_ROOT_PAGES, &CacheDefaults::successor_root_pages},
        {PF_CACHE_KIND_RECEIPT_TAIL_PAGES, &CacheDefaults::receipt_tail_pages},
        {PF_CACHE_KIND_CHAIN_SEGMENT_PAGES, &CacheDefaults::chain_segment_pages},
        {PF_CACHE_KIND_EQUITY_CURVE_PAGES, &CacheDefaults::equity_curve_pages},
        {PF_CACHE_KIND_TA_HISTORY_PAGES, &CacheDefaults::ta_history_pages},
        {PF_CACHE_KIND_FEED_CALENDAR_PAGES, &CacheDefaults::feed_calendar_pages},
        {PF_CACHE_KIND_RECORDED_SERIES_PAGES, &CacheDefaults::recorded_series_pages},
        {PF_CACHE_KIND_PROJECTION_EXIT_PAGES, &CacheDefaults::projection_exit_pages},
    }};
    auto next = detail::copy_cache_policy_v1(descriptor, fields);
    std::array<bool, 64> named{};
    auto plan = distribute_memory(descriptor, next, named);
    as_native_consumer(execution_consumer()).set_cache_policy_config(next, std::move(plan), named);
    return 0;
}

const CacheDefaults& BacktestEngine::cache_policy_config() const {
    return as_native_consumer(execution_consumer()).cache_policy_config();
}

const CacheDefaults& BacktestEngine::cache_policy_for_run() const {
    return as_native_consumer(execution_consumer()).cache_policy_for_run();
}

void BacktestEngine::set_trade_cache_policy(const TradeCachePolicy& policy) {
    auto& consumer = as_native_consumer(execution_consumer());
    if (report_sink_setter_status() != 0 || consumer.scratch_policy_setter_busy())
        detail::reject_cache_policy("frozen", "trade cache policy is frozen for the current run");
    consumer.set_trade_cache_policy_config(policy);
}

const TradeCachePolicy& BacktestEngine::trade_cache_policy_for_run() const {
    return as_native_consumer(execution_consumer()).trade_cache_policy_for_run();
}

void BacktestEngine::set_scratch_io_policy(const ScratchIoPolicy& policy) {
    auto& consumer = as_native_consumer(execution_consumer());
    if (report_sink_setter_status() != 0 || consumer.scratch_policy_setter_busy())
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", "scratch_io_policy"}, {"reason", "frozen"}},
            "scratch I/O policy is frozen for the current run");
    consumer.set_scratch_io_policy_config(policy);
}

int BacktestEngine::set_scratch_io_policy_v1(const pf_scratch_io_policy_v1* descriptor) {
    auto& consumer = as_native_consumer(execution_consumer());
    if (report_sink_setter_status() != 0 || consumer.scratch_policy_setter_busy())
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", "scratch_io_policy"}, {"reason", "frozen"}},
            "scratch I/O policy is frozen for the current run");
    ScratchIoPolicy next;
    if (descriptor) {
        if (descriptor->struct_size != sizeof(*descriptor))
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", "scratch_io_policy"}, {"reason", "unparseable_value"}},
                "scratch I/O policy descriptor size is invalid");
        if (descriptor->version != 1)
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", "scratch_io_policy"}, {"reason", "invalid_enum_option"}},
                "scratch I/O policy version is unsupported");
        for (const auto reserved : descriptor->reserved)
            if (reserved != 0)
                throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                    {{"input", "scratch_io_policy"}, {"reason", "unparseable_value"}},
                    "scratch I/O policy reserved word is nonzero");
        next.write_batch_bytes = descriptor->write_batch_bytes;
    }
    consumer.set_scratch_io_policy_config(next);
    return 0;
}

const ScratchIoPolicy& BacktestEngine::scratch_io_policy_config() const {
    return as_native_consumer(execution_consumer()).scratch_io_policy_config();
}

const ScratchIoPolicy& BacktestEngine::scratch_io_policy_for_run() const {
    return as_native_consumer(execution_consumer()).scratch_io_policy_for_run();
}

template<class Dispatch>
auto NativeExecutionConsumer::with_run_scopes(NativeStrategyHost& engine,
                                               NativeFailureOperation operation,
                                               Dispatch dispatch, int bars) -> decltype(dispatch()) {
    const auto invoke = [&](std::shared_ptr<detail::ScratchRun> run, auto store,
                            CacheCapacity pages, const ScratchIoPolicy& io) {
        const detail::ScratchRun::Scope scratch(run);
        std::optional<ScriptCacheScope> script_cache;
        if (run && run->memory()) {
            if constexpr (std::is_same_v<decltype(store), CacheCapacity>) {
                auto policy = detail::script_cache_slot()->policy;
                if (run->limited()) {
                    policy.resident_bytes = link_config_->plan->script.resident_bytes;
                    store.capacity_bytes = policy.resident_bytes;
                }
                script_cache.emplace(std::make_shared<detail::ScriptCacheBudget>(
                    policy, run->memory(), run->limited() ? detail::script_store_minimum : 0),
                    std::in_place);
            } else if (store) {
                script_cache.emplace(store->budget, std::in_place);
            }
        }
        const detail::ScriptRunScope script(std::move(store));
        const tz_util::ZoneRestoreScope zone_scope;
        const WindowCacheScope cache_scope(numeric_window_capacity(pages, io));
        return dispatch();
    };
    try {
        if (operation == NativeFailureOperation::Begin) {
            // Retry only a start that ran out of memory before consuming a run.
            // The host may supply its settings before the call or during startup.
            if (auto* prior = std::get_if<NativeFailed>(&state_);
                prior && prior->failure.code == NativeFailureCode::Allocation
                && prior->failure.operation == NativeFailureOperation::Begin) {
                if (!prior->spec)
                    state_.emplace<NativeUnconfigured>();
                else if (spec_ptr()->identity.run_number > consumed_high_water_)
                    state_ = NativeReady{std::move(*prior->spec)};
            }
            const auto pages = cache_policy_config().ta_history_pages;
            // Streamed reports share one small window of pages across all files.
            // Spill older pages without changing the history owners' budgets.
            const auto& plan = link_config_->plan; // its page limit can only lower the window
            const bool streamed = engine.report_sink_state_.enabled;
            const auto window = streamed
                ? CacheDefaults::streamed_spill_bytes : CacheDefaults::default_spill_bytes;
            // A plan counts all pages of its window, so its run may have them from the start.
            const auto first = streamed || plan ? window : CacheDefaults::first_spill_bytes;
            std::shared_ptr<detail::StoreMemory> memory;
            if (plan) memory = std::make_shared<detail::StoreMemory>(plan->limits);
            else if (detail::StoreMemory::observe) memory = std::make_shared<detail::StoreMemory>();
            const detail::HeapFiles::Run heap(report_scratch_directory(engine));
            return invoke(std::make_shared<detail::ScratchRun>(pages.capacity_bytes,
                              report_scratch_directory(engine), window, memory, living_limits(engine, bars), first),
                          pages, pages, scratch_io_policy_config());
        }
        return invoke(scratch_run(), script_store(), cache_policy_for_run().ta_history_pages,
                      scratch_io_policy_for_run());
    } catch (const std::bad_alloc& error) {
        // Only a start replaces the previous attempt's rows.
        std::optional<AttemptScope> attempt;
        if (operation == NativeFailureOperation::Begin) attempt.emplace(*this);
        fail(engine, NativeFailure{NativeFailureCode::Allocation, operation});
        render_exception(engine, error);
        return decltype(dispatch())();
    }
}

void NativeExecutionConsumer::within_run(BacktestEngine& engine, const std::function<void()>& work) {
    with_run_scopes(engine, NativeFailureOperation::Stream, [&] { work(); });
}

void BacktestEngine::run(const Bar* bars, int n) {
    NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Begin, [&] {
        execution_consumer().run_simple(*this, bars, n);
    }, n);
}

void BacktestEngine::run(const Bar* input_bars, int n_input,
                         const std::string& input_tf,
                         const std::string& script_tf,
                         int bar_magnifier,
                         int magnifier_samples,
                         MagnifierDistribution magnifier_dist) {
    NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Begin, [&] {
        execution_consumer().run_tf(*this, input_bars, n_input, input_tf, script_tf,
                                    bar_magnifier, magnifier_samples, magnifier_dist);
    }, n_input);
}

void BacktestEngine::run(const Bar* input_bars, int n_input,
                         const std::string& input_tf,
                         const std::string& script_tf,
                         const std::unordered_map<std::string, std::string>& inputs,
                         const SymInfo& syminfo,
                         const void* overrides,
                         int bar_magnifier,
                         int magnifier_samples,
                         MagnifierDistribution magnifier_dist) {
    struct QuantityStepScope {
        double& step;
        double previous;
        ~QuantityStepScope() { step = previous; }
    } const quantity_step{qty_step_, qty_step_};
    NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Begin, [&] {
        execution_consumer().run_rich(*this, input_bars, n_input, input_tf, script_tf,
                                      inputs, syminfo, overrides, bar_magnifier,
                                      magnifier_samples, magnifier_dist);
    }, n_input);
}

bool BacktestEngine::stream_begin(const Bar* warmup_bars, int n_warmup,
                                  const std::string& input_tf,
                                  const std::string& script_tf) {
    return NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Begin, [&] {
        return execution_consumer().stream_begin(*this, warmup_bars, n_warmup, input_tf, script_tf);
    }, n_warmup);
}

bool BacktestEngine::stream_push_bar(const Bar& bar) {
    return NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Input, [&] {
        return execution_consumer().stream_push_bar(*this, bar);
    });
}

bool BacktestEngine::stream_push_tick(const TradeTick& tick) {
    return NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Input, [&] {
        return execution_consumer().stream_push_tick(*this, tick);
    });
}

bool BacktestEngine::stream_push_calculation(double price, int64_t timestamp_ms) {
    auto& consumer = NativeExecutionConsumer::bound(*this);
    return consumer.with_run_scopes(*this, NativeFailureOperation::Input, [&] {
        return consumer.stream_push_calculation(*this, price, timestamp_ms);
    });
}

bool BacktestEngine::stream_push_ticks(const TradeTick* ticks, int n) {
    return NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Input, [&] {
        return execution_consumer().stream_push_ticks(*this, ticks, n);
    });
}

bool BacktestEngine::stream_push_c_ticks(const pf_trade_tick_t* ticks, int n) {
    auto& consumer = NativeExecutionConsumer::bound(*this);
    return consumer.with_run_scopes(*this, NativeFailureOperation::Input, [&] {
        return consumer.stream_push_c_ticks(*this, ticks, n);
    });
}

bool BacktestEngine::stream_advance_time(int64_t timestamp_ms) {
    return NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Stream, [&] {
        return execution_consumer().stream_advance_time(*this, timestamp_ms);
    });
}

bool BacktestEngine::stream_end(bool finalize_partial_input_bar) {
    return NativeExecutionConsumer::bound(*this).with_run_scopes(*this, NativeFailureOperation::Stream, [&] {
        return execution_consumer().stream_end(*this, finalize_partial_input_bar);
    });
}

void BacktestEngine::source_stream_entry_comment(const PyramidEntry&, std::string&) const {}

int BacktestEngine::observe_last_bar_dual_entry_path_v1() const { return 0; }
int BacktestEngine::observe_pending_count_v1() const { return 0; }
int BacktestEngine::observe_pending_copy_v1(int, pf_pending_order_v1_t*) const { return -1; }
int BacktestEngine::observe_probe_fill_qty(int, double, double*, int*, int*) const {
    return -1;
}
int BacktestEngine::observe_pending_level_resolved(int) const { return -1; }
int BacktestEngine::observe_pending_effective_levels(int, double*, double*, double*) const {
    return -1;
}
double BacktestEngine::observe_trail_best_price_v1() const {
    const auto* consumer = execution_consumer_slot_.ptr.get();
    return consumer ? as_native_consumer(*consumer).best_price()
                    : std::numeric_limits<double>::quiet_NaN();
}

// Host run-mode overrides behind the frozen C setters (native_host.hpp): the
// kernel models no forming tail bar. Accepted and inert, exactly what the
// flags always were on a native host; false tells a C++ caller that no
// such mode exists here.
bool BacktestEngine::set_realtime_tail(bool, int) {
    guard_native_mutation("set_realtime_tail");
    return false;
}
bool BacktestEngine::set_probe_suppress_tail_logic(bool) {
    guard_native_mutation("set_probe_suppress_tail_logic");
    return false;
}

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
// This setter is the source host's split-feed door: its contract is that
// host's chart-slice mapping, and the kernel base keeps answering false
// without a word, as every pre-begin setter pin expects. A host with no
// source layer declares its finer bars in the run spec instead
// (NativeRunSpec::auxiliary_feed, or NativeStrategyHost::declare_auxiliary_feed
// at begin).
bool BacktestEngine::set_aux_security_feed(const Bar*, int, const std::string&) {
    guard_native_mutation("set_aux_security_feed");
    return false;
}
bool BacktestEngine::set_aux_security_feed_borrowed(const Bar*, int, const std::string&) {
    guard_native_mutation("set_aux_security_feed_borrowed");
    return false;
}
bool BacktestEngine::source_aux_security_feed_enabled() const { return false; }
void BacktestEngine::source_aux_security_input_view(const Bar*&, int&) const {}
// The second, finer feed (aux_finer_feed.hpp) belongs to a host that reads its
// slices. The kernel base reads none, so it keeps none and answers false, as
// it does for the first feed above.
bool BacktestEngine::set_aux_security_finer_feed(const Bar*, int, const std::string&) {
    guard_native_mutation("set_aux_security_finer_feed");
    return false;
}
#endif

// The same shape for the four request-data doors of a source host
// (strategy_set_symbol_feed and its siblings): the kernel base answers false
// without a word. A host with no source layer installs another instrument's
// bars as NativeRunSpec::instrument_feeds; recorded request values and symbol
// facts are a source language's, and no kernel decision reads them.
bool BacktestEngine::set_symbol_feed(const std::string&, const std::string&, const Bar*,
                                     const int64_t*, int) {
    guard_native_mutation("set_symbol_feed");
    return false;
}
bool BacktestEngine::set_symbol_feed_column(const std::string&, const std::string&,
                                            const std::string&, const double*, int) {
    guard_native_mutation("set_symbol_feed_column");
    return false;
}
bool BacktestEngine::set_symbol_facts(const std::string&, const std::string&,
                                      const std::string&) {
    guard_native_mutation("set_symbol_facts");
    return false;
}
bool BacktestEngine::set_recorded_series(const std::string&, const int64_t*, const double*,
                                         int) {
    guard_native_mutation("set_recorded_series");
    return false;
}
// Rates by pairs of currencies are a source host's as well. A host with no
// source layer states the one rate of its account in its run spec or curve.
bool BacktestEngine::set_currency_rate_series(const std::string&, const std::string&,
                                              const std::int64_t*, const double*,
                                              std::int64_t) {
    guard_native_mutation("set_currency_rate_series");
    return false;
}
// The chart's own bars beside a finer input: the same shape.
bool BacktestEngine::set_chart_bars(const Bar*, int) {
    guard_native_mutation("set_chart_bars");
    return false;
}

double BacktestEngine::initial_capital() const {
    // Configure stages the accepted spec; begin copies its capital into
    // initial_capital_, which report metrics use. Read the spec even before
    // begin, including after a completed host is configured for another run.
    if (const auto* spec = native_state().spec) return spec->initial_capital;
    return initial_capital_;
}

std::pair<std::size_t, std::size_t> NativeExecutionConsumer::store_sizes() const {
    detail::MemoryPlan sizes;
    sizes.trade = trade_cache_config_;
    sizes.native = requests_.instance_->configured;
    sizes.link = *link_config_;
    sizes.script = detail::script_cache_slot()->policy;
    sizes.pages = 0; // without a total the history size also pays for the shared pages
    auto policy = cache_policy_config_;
    const StoreTable table(sizes, policy, link_config_->named);
    // What a total has above all these sizes is for the tables of orders and lots.
    constexpr auto tables = detail::LiveMemory::default_limit;
    const auto most = table.sum + std::min(tables, std::numeric_limits<std::size_t>::max() - table.sum);
    const auto& plan = link_config_->plan;
    return {table.minimum, plan ? plan->total : most};
}

}  // inline namespace engine_script_run_v23
}  // namespace pineforge
