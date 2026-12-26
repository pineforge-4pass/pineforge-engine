// SPDX-License-Identifier: Apache-2.0
// What one run holds outside its stores, counted before it starts. Every line
// reads the record it counts, so a changed record changes the number.
#include "memory_plan.hpp"
#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "native_feed_period.hpp"
#include "native_journal_codec.hpp"
#include "report_replay.hpp"
#include "report_scratch.hpp"
#include "report_sink_writer.hpp"
#include "setting_edits.hpp"
#include "trading_day.hpp"

#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/drawing.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/order_run.hpp>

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

namespace {

// The row of a lot that a close or a cancel ranks (order_machine.cpp).
constexpr std::uint64_t kRankedLotBytes = 24;
// What a fill stages for each lot that it closes: its number and units, the lot that is left,
// and the row of its trade.
constexpr std::uint64_t kStagedBytes = 16 + 64 + 216;

} // namespace

std::uint64_t detail::machine_files(const Living& all) noexcept {
    namespace om = order_machine;
    using om::storage::Index;
    using om::storage::Text;
    const auto renewed = [](std::uint64_t rows, std::uint64_t slot) { return times(renewed_slots(rows), slot); };
    const auto fresh = [](std::uint64_t rows, std::uint64_t slot) { return times(round_slots(rows), slot); };
    // The book that the calls play on. When its list has just doubled, the file holds it up to
    // three times. A row keeps the room of its name, which at most doubles, for the next lot.
    const auto lots = plus(times(times(list_rows(all.lots), 3), om::ProjectedBook::row_bytes),
                           times(all.lots, plus(name_bytes(all.letters), times(2 * 2, all.letters))));
    // The group of each order and call, and what has taken a part of each lot, by its place and by
    // its name. A name in a key counts like a row: what stands twice, and once for one bar.
    const auto groups = plus(all.orders, all.terms);
    const auto keys = plus(
        renewed(groups, Index<om::Ticket>::slot_bytes),
        renewed(all.exits, Index<Text>::slot_bytes + Index<>::slot_bytes),
        times(times(3, all.letters), plus(groups, times(2, all.exits))));
    // One bar in which every order and every exit has its turn at one price. Three indexes know the
    // orders that have moved, the exits that had their turn and those that are made anew while
    // trails move. Each turn leaves a fill with three names. An opening also names both prices of
    // each exit that waited for it.
    const auto turns = plus(all.orders, all.exits);
    const auto bar = plus(
        renewed(all.orders, Index<om::Ticket>::slot_bytes), fresh(all.exits, 2 * Index<>::slot_bytes),
        times(slice_rows(turns), om::Fills::row_bytes),
        times(turns, plus(sizeof(om::Taken), times(3, all.letters))),
        times(all.children, plus(4 * 2 * sizeof(om::Fill::ArmCodec::Record), times(2, all.letters))));
    // The last call before that bar, because each call starts its lists anew. A cancel takes the
    // most: it looks up every order and exit by number and by lot, notes the groups that they
    // leave, says what has gone and asks all lots in order. Two more indexes find the calls that
    // have ended and the names of their lots.
    const auto call = plus(
        fresh(turns, Index<>::slot_bytes), fresh(all.lots, Index<om::Ticket>::slot_bytes),
        fresh(all.terms, 2 * Index<>::slot_bytes),
        times(list_rows(turns), sizeof(om::storage::SavedName) + 2 * sizeof(om::Ticket)),
        times(slice_rows(turns), om::Outcomes::row_bytes),
        times(plus(times(turns, 2), all.terms), all.letters),
        times(list_rows(all.lots), 2 * kRankedLotBytes));
    // Each order is then cancelled, placed, started and filled, each exit that waits for one is
    // placed and armed with three prices, and each exit is started and filled. An event has two names.
    const auto events = plus(
        times(all.orders, plus(4 * kPlacedOrder + kCancelled + kAccepted + kStarted + kFilled,
                               times(4 * 2, all.texts))),
        times(all.children, times(3, plus(2 * kPlacedExit + kAccepted + kArmed, times(2 * 2, all.texts)))),
        times(all.exits, plus(2 * kPlacedExit + kStarted + kFilled, times(2 * 2, all.texts))));
    // And one fill that closes all lots. It lists them when it is offered, booked and told, and its
    // event names them.
    const auto close = plus(times(slice_rows(all.lots), 3 * sizeof(om::Taken)),
                            times(list_rows(all.lots), kRankedLotBytes),
                            times(all.lots, kRankedLotBytes + kStagedBytes + sizeof(om::Ticket)));
    return plus(lots, keys, call, bar, events, close);
}

inline namespace engine_script_run_v23 {
namespace {

using namespace detail;

// What a program has there beside that. Its events also say which parent, group and batch an order
// has, what has frozen its size and what has bound it to its lots. It lists the openings that a
// close names, the starts that it has not been told of yet and the market orders, and for each lot
// of a fill what the account has booked. Requests beyond the rows that stay in memory
// (native_order_book.hpp) are written as they are, with an entry in the table of priorities and one
// in the table of new prices. Both files are written anew, beside the old ones, when two thirds of
// the entries or half of the bytes are given up.
std::uint64_t program_files(const Living& all) noexcept {
    using order_machine::storage::Index;
    constexpr std::uint64_t events = 6 * (kPlacedExit + 8) - 4 * kPlacedOrder + kArmed, start = 48;
    const auto lists = plus(
        times(all.orders, plus(events, times(2 * 2, all.texts))),
        times(renewed_slots(plus(times(all.orders, 2), 64)), Index<std::uint64_t>::slot_bytes),
        times(times(kept_rows(all.orders), 2), start),
        times(round_slots(all.orders), Index<>::slot_bytes),
        times(slice_rows(all.lots), sizeof(order_machine::Account::Posted)));
    if (all.orders <= native_order::ResidentRows::book) return lists;
    constexpr std::uint64_t entry = 56 + 8, slots = 48 + 16, free_room = 2 * 1024 * 1024;
    return plus(lists, times(all.orders, 4 * (sizeof(native_order::LiveRequest)
                                              + sizeof(native_order::RequestDefinition) + 2 * entry + slots)),
                free_room);
}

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

// What finds a row by its number (live_rows.hpp): a page of 64 numbers and two entries that find
// the page. Numbers that stand far apart have a page each.
constexpr std::uint64_t kNumberBytes = 64 * 4 + 2 * 16;
// What each of a program's newest requests takes beside its row: its place in the queue and one
// among the free rows, and that of its number.
constexpr std::uint64_t kRequestPlaceBytes = 16 + 4 + kNumberBytes;

// A program makes its orders up while it runs, so they count like the names that a script
// makes up: to a fixed number, and a run that can go above it has a bit. A limit that the
// program has set counts whole, because no order goes above it.
void count_program(const NativeRunSpec* spec, MemoryParts& parts) noexcept {
    const auto limit = spec ? spec->max_unfilled_orders : order_machine::kDefaultMaxUnfilledOrders;
    const auto most_lots = spec ? spec->max_open_lots : std::nullopt;
    const auto made = limit == order_machine::kDefaultMaxUnfilledOrders ? std::min(limit, kMostMade) : limit;
    if (limit > made) parts.open |= OpenPlace::orders;
    if (!most_lots) parts.open |= OpenPlace::lots;
    parts.lots = most_lots.value_or(0);
    parts.label_bytes = kIdBytes;
    parts.open |= OpenPlace::labels;
    // Its level lies beside each order, and a plain one at market has a short row before. A
    // trail is an order like any other, and each order can be the member of a group. It can wait
    // for another one to open or have such children, and be a close that meets its lots at the
    // next price or loses them to a fill. One price can arm or end all of them, by a list, and a
    // fill that ends a lot lists the closes that it has to ask. The newest ones have a row in the
    // book of requests too, and what was asked beside it. The trails that run have a list of
    // their places and rows. One that has left stays in it until the next price, when another
    // can already run in its place.
    const auto requests = std::min<std::uint64_t>(made, native_order::ResidentRows::book);
    parts.order_tables = plus(
        times(growing_slots(made), order_machine::OrderQueue::row_bytes + sizeof(order_machine::Band)
                                       + sizeof(order_machine::State::AtMarket)
                                       + order_machine::Children::row_bytes + kNumberBytes
                                       + order_machine::Machine::met_bytes()
                                       + sizeof(NativeOrderLink::Close) + sizeof(void*)
                                       + sizeof(std::size_t)),
        times(growing_slots(times(made, 2)), 2 * sizeof(order_machine::Ticket)),
        times(made, order_machine::Machine::member_bytes()), turn_bytes(made),
        times(growing_slots(requests), sizeof(std::optional<native_order::LiveRequest>) + kRequestPlaceBytes));
    parts.order = times(requests, sizeof(native_order::RequestDefinition) + 4 * sizeof(void*));
    // A close that names openings has a list of them, another one goes by a roster, and a look for
    // their lots lists the places. A lot counts once in each of the three.
    parts.lot_tables = times(growing_slots(parts.lots),
                             sizeof(order_machine::Lot) + sizeof(order_machine::Account::Lot)
                                 + 3 * sizeof(order_machine::Ticket));
    // Every order and lot is named by its number. The label and the comment of an order can be
    // long, and a closed trade leaves them like the names of a script.
    Living all;
    all.orders = made;
    all.lots = parts.lots;
    all.texts = kIdBytes;
    parts.live_files = plus(machine_files(all), program_files(all));
    parts.trade_names = times(kTradeNames, text_heap(kIdBytes));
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
    } else {
        count_program(spec, parts);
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
    parts.lot_tables = plus(parts.lot_tables, times(growing_slots(lots), sizeof(PyramidEntry)),
                            times(growing_slots(times(lots, 2)), sizeof(order_machine::OpenedLot)));
    const auto lot_names = times(times(lots, 2), text_block(parts.label_bytes));
    parts.names = plus(parts.names, lot_names);
    parts.position = plus(parts.position, lot_names,
        times(listed(Rows::events), sizeof(std::uint64_t)),
        times(listed(Rows::decoded), sizeof(native_order::RequestHandle)),
        times(times(lots, 3), sizeof(std::uint64_t))); // while the fill settles
    // The records of waiting orders and events lie in stores, their two texts do not.
    parts.order = plus(parts.order, times(times(Rows::book + Rows::events, 2), label));
    // A run whose report the kernel records keeps its last point, with the
    // orders that waited there, until somebody asks for the digest. Once a lot
    // is cut the openings of all of them are with it, three words each.
    if (spec && spec->report_policy == NativeReportPolicy::KernelRecorded) {
        parts.order_tables = plus(parts.order_tables, report_digest_bytes(),
                                  times(times(lots, 3), sizeof(std::uint64_t)));
        // Behind the last point it can mark the lots that are still open.
        if (spec->report_open_position_at_end) parts.fixed = plus(parts.fixed, lot_marks_bytes());
    }
    parts.script = plus(parts.script, script_call_bytes(
        link_config_->plan ? link_config_->plan->script : script_cache_slot()->policy,
        *list_limits_, search));
    // A caller that took an end away left these lists without an upper number.
    for (const auto* limit : {&list_limits_->array, &list_limits_->matrix})
        if (limit->named() && !limit->maximum()) parts.open |= OpenPlace::lists;
    if (keeps_removed_drawings) parts.open |= OpenPlace::removed_drawings;

    auto& feed = parts.feed;
    const auto& own = engine.native_security_feeds_;
    feed = plus(feed, heap_bytes(own));
    bool chart_copy = engine.aux_security_feed_enabled();
    const auto chart = internal::native_feed_period(
        run.script_tf.empty() ? run.input_tf : run.script_tf);
    for (const auto& one : own) {
        feed = plus(feed, heap_bytes(one.tf), heap_bytes(one.bars));
        // A run of rows of a day or shorter can hold days, weeks and months twice (open_native_feeds).
        if (calendar_period_for(one.tf) != CalendarPeriod::NONE) feed = plus(feed, heap_bytes(one.bars));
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
    // The setting, the run's own and what stands beside the trading days that are kept (internal::kept_days_bytes).
    feed = plus(feed, times(calendar, 2 + internal::most_kept_symbols));
    if (spec) {
        feed = plus(feed, feed_heap_bytes(spec->instrument_feeds), heap_bytes(spec->subscriptions));
        for (const auto& one : spec->subscriptions) feed = plus(feed, heap_bytes(one.authoritative_bars));
        if (spec->auxiliary_feed) feed = plus(feed, heap_bytes(spec->auxiliary_feed->bars));
        if (const auto* finer = spec->intrabar.lower()) feed = plus(feed, heap_bytes(finer->bars));
    }

    auto& fixed = parts.fixed;
    fixed = plus(fixed, sizeof(*this), sizeof(AdmissionPolicies), sizeof(PendingWindows),
        sizeof(CacheDefaults::LinkWindows), sizeof(MemoryPlan), sizeof(StoreMemory),
        sizeof(ScratchRun), sizeof(ListLimits),
        input_hooks_ ? SettingEdits::list_bytes() : 0, // settings changed during a stream
        CacheDefaults::calendar_text_bytes, CacheDefaults::calendar_context_bytes,
        CacheDefaults::calendar_argument_bytes, session_argument_bytes(),
        2 * Text::chunk_bytes + Text::time_work_bytes + Text::path_bytes,
        // The metric fold, its curve reader, two curve writers and one window.
        5 * report_sink::kScratchBlockBytes);
    // What every run opens at its begin and holds to its end: the heads of its journal and of the driver's
    // windows, the queue of a program's orders with the five pools of its machine, which a script's run has
    // too, and two memories of the chart's trading days: by its hours, and as if they were open on every day.
    // Beside them stand the days that the list of all trading days keeps, those of as many symbols as it can.
    const auto hours = spec ? spec->session.size() : 0;
    fixed = plus(fixed, native_order::WorkingRequestCore::head_bytes(), window_heads_bytes(),
        sizeof(NativeOrderLink), 5 * sizeof(order_machine::storage::Pool),
        2 * native_calendar::day_memory_bytes(std::max(hours, kSessionChars)),
        internal::most_kept_symbols * internal::kept_days_bytes(std::max(hours, info.session.size())));
    // The names of a trace that the run finds in memory.
    if (engine.trace_enabled()) {
        const auto traced = traced_names(cache_policy_config_.name_cache_bytes);
        fixed = plus(fixed, times(traced, plus(node_bytes<decltype(engine.trace_name_index_)>,
                                               text_heap(traced_name_chars))),
                     times(growing_slots(traced), sizeof(void*)));
    }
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
    // A replay file has a writer too, the second one beside a sink's. The points that it has still to get
    // lie in a file, and one window of them in memory.
    if (engine.report_replay_state())
        fixed = plus(fixed, sizeof(report::ReportReplay), sink.enabled ? 0 : report_sink::kWriterBytes);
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

    // The orders' tables come first in what the tables take of the memory.
    const auto counted = plus(parts.order_tables, parts.lot_tables);
    parts.living = tables_in_memory(counted);
    const auto of_orders = std::min(parts.order_tables, parts.living);
    parts.order = plus(parts.order, of_orders);
    parts.position = plus(parts.position, parts.living - of_orders);
    parts.live_files = plus(parts.live_files, counted - parts.living);
    return parts;
}

// With a total for the stores there is a limit for the whole program too. Its caller sets
// aside what the plan counts for these tables and for the names in them, and keeps as much
// free as the stores have above their minimum, but no more than 16 MiB. The tables get half
// of this free room. The other half is for names, and for the rest that grows with orders
// and lots.
LiveMemory::Limits NativeExecutionConsumer::living_limits(const BacktestEngine& engine, int bars) const {
    const auto& plan = link_config_->plan;
    if (!plan) return {};
    detail::MemoryRun run;
    run.bars = static_cast<std::uint64_t>(std::max(bars, 0));
    const auto parts = memory_parts(engine, run);
    const auto half = std::min<std::uint64_t>(plan->above_minimum, 16 * 1024 * 1024) / 2;
    const auto tables = plus(parts.living, half, plan->unused); // of a total that fills every store
    return {static_cast<std::size_t>(std::clamp<std::uint64_t>(
                tables, LiveMemory::least_limit, LiveMemory::default_limit)),
            static_cast<std::size_t>(std::min<std::uint64_t>(
                plus(parts.names, half), LiveMemory::largest_block))};
}

// A source host answers with its own book, and without one while all its names are short.
order_machine::Machine* NativeExecutionConsumer::named_book() const {
    if (input_hooks_ && input_hooks_->book) return input_hooks_->book(host_cleanup_owner_);
    return orders_ ? &orders_->machine_ : nullptr;
}

void NativeExecutionConsumer::count_names(const BacktestEngine& engine, LiveMemory& living) const {
    const auto* book = named_book();
    if (!book || living.counted(order_machine::Run::revision(*book))) return;
    // An order of a program has a number for its name, so there only the lots carry texts.
    std::size_t bytes = input_hooks_ ? order_machine::Run::name_bytes(*book) : 0;
    if (engine.pyramid_entries_.text_bytes()) {
        for (const auto& lot : engine.pyramid_entries_)
            bytes += LiveMemory::text_bytes(lot.entry_id) + LiveMemory::text_bytes(lot.entry_comment);
    }
    living.names(bytes, order_machine::Run::revision(*book));
}

// Names that find no room even then take more than their share, and the run goes on. Until some of
// them are gone each new table lies in the work file. So the tables are looked through only when the
// book has changed since the last count.
void NativeExecutionConsumer::settle_names(NativeStrategyHost& engine, LiveMemory& living) {
    const auto* book = named_book();
    if (!book || living.counted(order_machine::Run::revision(*book))) return;
    count_names(engine, living);
    if (!living.crowded()) return;
    order_machine::Run::make_room(*named_book());
    ::pineforge::detail::make_room(engine.pyramid_entries_);
}

std::string NativeExecutionConsumer::names_failure(const BacktestEngine& engine,
                                                   const std::exception& error) const {
    auto* living = LiveMemory::current();
    if (!living || !living->counts_names() || !dynamic_cast<const std::bad_alloc*>(&error)) return {};
    count_names(engine, *living);
    if (!living->crowded()) return {};
    const auto* book = named_book();
    return LiveMemory::names_reason + std::to_string(std::string().capacity())
        + " characters stay in memory: those of " + std::to_string(book->orders().size())
        + " waiting orders and " + std::to_string(book->lots().size()) + " open lots take "
        + std::to_string(living->names()) + " bytes, and this run has room for "
        + std::to_string(living->name_room());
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
        next.open_lots = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(parts.lots, std::numeric_limits<std::uint32_t>::max()));
        next.list_bytes = parts.list;
        next.chart_bar_text_bytes = parts.bar_text;
        next.chart_bar_row_bytes = parts.bar_rows;
        next.live_file_bytes = parts.live_files;
        next.trade_name_bytes = parts.trade_names;
        next.trade_returned_bytes = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(parts.trade_returned, std::numeric_limits<std::uint32_t>::max()));
        *plan = next;
        return 0;
    } catch (...) {
        return -1;
    }
}

} // inline namespace engine_script_run_v23
} // namespace pineforge
