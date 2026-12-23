// SPDX-License-Identifier: Apache-2.0
// What one run holds outside its stores, counted before it starts. Every line
// reads the record it counts, so a changed record changes the number.
#include "memory_plan.hpp"
#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "native_feed_period.hpp"
#include "native_journal_codec.hpp"
#include "report_scratch.hpp"
#include "report_sink_writer.hpp"

#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/memory_plan.h>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace pineforge {

std::uint64_t (*detail::text_search_bytes)(std::uint64_t) = nullptr;

std::uint64_t detail::feed_heap_bytes(const std::vector<NativeInstrumentFeed>& feeds) noexcept {
    auto bytes = heap_bytes(feeds);
    for (const auto& feed : feeds) {
        bytes = plus(bytes, heap_bytes(feed.instrument), heap_bytes(feed.tf), heap_bytes(feed.bars),
                     heap_bytes(feed.close_ms), heap_bytes(feed.columns));
        for (const auto& column : feed.columns)
            bytes = plus(bytes, heap_bytes(column.name), heap_bytes(column.values));
    }
    return bytes;
}

inline namespace engine_script_run_v23 {
namespace {

using namespace detail;

// A usual pattern is no longer than this.
constexpr std::uint64_t kPatternChars = 1024;

// The largest work space of one script call. A value over one of these sizes
// lives on disk, but a call still needs its operands and its result at once.
// `limits`: where the lists end; without an end one counts at its window's size.
// `search`: what a pattern search holds.
std::uint64_t script_call_bytes(const ScriptCachePolicy& policy, const ListLimits& limits,
                                std::uint64_t search) noexcept {
    const auto longest = [](const ListLimit& limit, std::uint64_t window) {
        return limit.maximum() ? limit.maximum() : window;
    };
    const auto cells = longest(limits.matrix, policy.matrix_cells);
    const std::uint64_t text = plus(policy.string_chars, 1);
    const auto side = static_cast<std::uint64_t>(std::ceil(std::sqrt(static_cast<double>(cells))));
    const auto largest = std::max({
        // The pseudoinverse of a square matrix: the work space that
        // NumericMatrix::pinv states, and the copy of an operand on disk.
        times(plus(times(4, cells), times(2, times(side, side)), times(6, side)), sizeof(double)),
        // A text of separators only, split into empty texts.
        plus(times(growing_slots(text), sizeof(std::string)), text),
        // A list of texts turned into one array.
        times(longest(limits.array, policy.array_elements), sizeof(std::string)),
        // A failure's text, twice and once more with every character escaped.
        times(9, text),
        search});
    return plus(largest, text); // and one row over the size of its window
}

} // namespace

detail::MemoryParts NativeExecutionConsumer::memory_parts(
        const BacktestEngine& engine, const detail::MemoryRun& run) const {
    using Rows = native_order::ResidentRows;
    using Text = CacheDefaults::TextWindows;
    MemoryParts parts;
    const auto* spec = state_spec();
    if (input_hooks_ && input_hooks_->memory) {
        input_hooks_->memory(host_cleanup_owner_, run, parts);
    } else if (spec && spec->max_open_lots) {
        parts.lots = *spec->max_open_lots;
    } else {
        parts.open |= OpenPlace::lots;
    }
    std::uint64_t search = 0;
    if (text_search_bytes) {
        search = text_search_bytes(parts.pattern_bytes.value_or(kPatternChars));
        if (!search || !parts.pattern_bytes) parts.open |= OpenPlace::text_search;
    }

    // Open lots, and the lots that the settled events in memory list. An
    // event lists every lot that its fill took a part of.
    const auto label = text_heap(parts.label_bytes);
    const auto lots = parts.lots;
    const auto listed = [&](std::uint64_t events) {
        const auto each = times(lots, events);
        return parts.cuts ? std::min(each, plus(times(parts.cuts, plus(lots, events)), events,
                                                parts.made_exits)) : each;
    };
    parts.position = plus(parts.position,
        times(growing_slots(lots), sizeof(PyramidEntry)), times(times(lots, 2), label),
        times(listed(Rows::events), sizeof(std::uint64_t)),
        times(listed(Rows::decoded), sizeof(native_order::RequestHandle)),
        times(times(lots, 3), sizeof(std::uint64_t))); // while the fill settles
    // The records of waiting orders and events lie in stores, their two texts do not.
    parts.order = plus(parts.order, times(times(Rows::book + Rows::events, 2), label));
    parts.script = plus(parts.script, script_call_bytes(
        link_config_->plan ? link_config_->plan->script : script_cache_slot()->policy,
        *list_limits_, search));
    // A caller that took an end away left these lists without an upper number.
    for (const auto* limit : {&list_limits_->array, &list_limits_->matrix})
        if (limit->named() && !limit->maximum()) parts.open |= OpenPlace::lists;

    auto& feed = parts.feed;
    const auto& own = engine.native_security_feeds_;
    feed = plus(feed, heap_bytes(own));
    bool chart_copy = engine.aux_security_feed_enabled();
    const auto chart = internal::native_feed_period(
        run.script_tf.empty() ? run.input_tf : run.script_tf);
    for (const auto& one : own) {
        feed = plus(feed, heap_bytes(one.tf), heap_bytes(one.bars));
        if (chart && internal::native_feed_period(one.tf) == chart) chart_copy = false;
    }
    // Beside a finer feed the run keeps the chart rows as a feed of their own.
    if (chart_copy)
        feed = plus(feed, times(parts.chart_rows.value_or(run.bars), sizeof(Bar)),
                    text_heap(run.script_tf.size()),
                    times(growing_slots(own.size() + 1), sizeof(own[0])));
    // A rate curve: the engine's, the one that waits for the run, the run's,
    // and one more while the waiting one is replaced.
    const auto rates = std::max(engine.account_currency_fx_timestamps_.size(),
                                staged_fx_curve_ ? staged_fx_curve_->effective_from_ms.size() : 0);
    feed = plus(feed, heap_bytes(engine.account_currency_fx_timestamps_),
                heap_bytes(engine.account_currency_fx_rates_),
                times(times(rates, 4), sizeof(std::int64_t) + sizeof(double)));
    const auto& info = engine.syminfo_;
    std::uint64_t calendar = plus(heap_bytes(info.session_corrections),
        heap_bytes(info.session_holidays), heap_bytes(info.tick_table.thresholds),
        heap_bytes(info.tick_table.ticks));
    for (const auto& day : info.session_corrections) calendar = plus(calendar, heap_bytes(day.second));
    feed = plus(feed, times(calendar, 2)); // the setting and the run's own
    if (spec) {
        feed = plus(feed, feed_heap_bytes(spec->instrument_feeds), heap_bytes(spec->subscriptions));
        for (const auto& one : spec->subscriptions) feed = plus(feed, heap_bytes(one.authoritative_bars));
        if (spec->auxiliary_feed) feed = plus(feed, heap_bytes(spec->auxiliary_feed->bars));
        if (const auto* finer = spec->intrabar.lower()) feed = plus(feed, heap_bytes(finer->bars));
    }

    auto& fixed = parts.fixed;
    fixed = plus(fixed, sizeof(*this), sizeof(AdmissionPolicies), sizeof(PendingWindows),
        sizeof(CacheDefaults::LinkWindows), sizeof(MemoryPlan), sizeof(StoreMemory),
        sizeof(ScratchRun), sizeof(ListLimits), kCohortOpeningIndexBytes,
        CacheDefaults::default_order_bytes, // settings changed during a stream
        CacheDefaults::calendar_text_bytes, CacheDefaults::calendar_context_bytes,
        CacheDefaults::calendar_argument_bytes, session_argument_bytes(),
        2 * Text::chunk_bytes + Text::time_work_bytes + Text::path_bytes,
        // The metric fold, its curve reader, two curve writers and one window.
        5 * report_sink::kScratchBlockBytes);
    // A host without work files gets its order tables as one block, held for the whole run.
    auto tables = engine.scratch_table_config_;
    if (tables.backend == ScratchTableBackend::bounded_memory) {
        const auto& m = tables.manifest; // no maximum at all selects this run's own
        if (!(m.K_q | m.B_q | m.K_e | m.B_e | m.K_c | m.B_c | m.U | m.B_U | m.V | m.B_V | m.R))
            tables.manifest = default_scratch_manifest(run.bars);
        fixed = plus(fixed, compute_layout(tables.manifest).slab_size, 2 * kScratchPageSize);
    }
    const auto& sink = engine.report_sink_state_;
    if (sink.enabled)
        fixed = plus(fixed, 2 * report_sink::kWriterBytes, Text::sink_path_bytes,
                     heap_bytes(sink.path), heap_bytes(sink.run_id), heap_bytes(sink.scratch_dir));
    std::uint64_t names = 0;
    for (const auto* text : {&info.ticker, &info.tickerid, &info.currency, &info.basecurrency,
             &info.type, &info.timezone, &info.session, &info.regular_hours, &info.extended_hours,
             &info.volumetype, &info.description, &info.country, &info.session_kind})
        names = plus(names, heap_bytes(*text));
    for (const auto& entry : engine.inputs_)
        names = plus(names, node_bytes<decltype(engine.inputs_)>, heap_bytes(entry.first),
                     heap_bytes(entry.second));
    for (const auto& entry : engine.syminfo_metadata_)
        names = plus(names, node_bytes<decltype(engine.syminfo_metadata_)>, heap_bytes(entry.first));
    names = plus(names, times(plus(engine.inputs_.bucket_count(),
                                   engine.syminfo_metadata_.bucket_count()), sizeof(void*)));
    fixed = plus(fixed, times(names, 2)); // the setting and the run's own
    return parts;
}

// Reads only. A refused call answers -1 and leaves the caller's record alone.
int native_memory_plan_v1(const BacktestEngine* engine, const pf_memory_plan_input_v1* input,
                          pf_memory_plan_v1* plan) noexcept {
    if (!engine || !input || !plan
        || input->struct_size != sizeof *input || input->version != 1
        || plan->struct_size != sizeof *plan || plan->version != 1 || input->chart_bars < 0
        || std::any_of(std::begin(input->reserved), std::end(input->reserved),
                       [](std::uint64_t word) { return word != 0; })) return -1;
    try {
        const auto& consumer = NativeExecutionConsumer::bound(*engine);
        const auto state = consumer.state_kind();
        if (consumer.scratch_policy_setter_busy()
            || (state != NativeLifecycleKind::Unconfigured && state != NativeLifecycleKind::Ready))
            return -1;
        detail::MemoryRun run;
        run.bars = static_cast<std::uint64_t>(input->chart_bars);
        if (input->input_tf) run.input_tf = input->input_tf;
        if (input->script_tf) run.script_tf = input->script_tf;
        const auto parts = consumer.memory_parts(*engine, run);
        const auto stores = consumer.store_sizes();
        pf_memory_plan_v1 next{};
        next.struct_size = sizeof next;
        next.version = 1;
        next.store_minimum_bytes = stores.first;
        next.store_bytes = stores.second;
        next.fixed_bytes = parts.fixed;
        next.feed_bytes = parts.feed;
        next.request_bytes = parts.request;
        next.position_bytes = parts.position;
        next.order_bytes = parts.order;
        next.script_bytes = parts.script;
        next.open_places = parts.open;
        next.list_bytes = parts.list;
        next.chart_bar_text_bytes = parts.bar_text;
        next.chart_bar_row_bytes = parts.bar_rows;
        *plan = next;
        return 0;
    } catch (...) {
        return -1;
    }
}

} // inline namespace engine_script_run_v23
} // namespace pineforge
