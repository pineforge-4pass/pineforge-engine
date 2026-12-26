// SPDX-License-Identifier: Apache-2.0
// What a Pine run holds outside the stores: open lots with their exits,
// waiting orders, the data of other symbols, the periods that a request with
// lookahead reads ahead, and the lists that the script keeps. The compiled
// module states its order and request sites, its lists and its longest texts.
// What it leaves out is counted at a fixed number, and a run that can go above
// that number sets a bit of open_places.
#include "pine_memory_plan.hpp"
#include "order_link_run.hpp"
#include "pine_host_reads.hpp"
#include "../engine_settlement_stage.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_feed_period.hpp"
#include "../setting_edits.hpp"
#include "../strategy_history_policy.hpp"
#include "../strategy_module_symbol.hpp"
#include "../trading_day.hpp"
#include "../../runner/json.hpp"

#include <orders/closes.hpp>

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace pineforge::source {
namespace detail {

extern "C" std::uint32_t strategy_capabilities_api_version() PF_WEAK_STRATEGY_EXPORT;
extern "C" int strategy_capabilities_receipt(pf_strategy_t, char*, std::size_t, std::size_t*,
                                             char*, std::size_t) PF_WEAK_STRATEGY_EXPORT;
extern "C" std::uint32_t strategy_order_shapes_api_version() PF_WEAK_STRATEGY_EXPORT;
extern "C" int strategy_order_shapes_receipt(pf_strategy_t, char*, std::size_t, std::size_t*,
                                             char*, std::size_t) PF_WEAK_STRATEGY_EXPORT;
extern "C" std::uint32_t strategy_id_sites_api_version() PF_WEAK_STRATEGY_EXPORT;
extern "C" int strategy_id_sites_receipt(pf_strategy_t, char*, std::size_t, std::size_t*,
                                         char*, std::size_t) PF_WEAK_STRATEGY_EXPORT;
extern "C" std::uint32_t strategy_memory_sites_api_version() PF_WEAK_STRATEGY_EXPORT;
extern "C" int strategy_memory_sites_receipt(pf_strategy_t, char*, std::size_t, std::size_t*,
                                             char*, std::size_t) PF_WEAK_STRATEGY_EXPORT;

} // namespace detail

namespace {

using live::Json;
using ::pineforge::detail::growing_slots;
using ::pineforge::detail::heap_bytes;
using ::pineforge::detail::index_slots;
using ::pineforge::detail::kept_rows;
using ::pineforge::detail::kIdBytes;
using ::pineforge::detail::kMostMade;
using ::pineforge::detail::kPlacedExit;
using ::pineforge::detail::kSessionChars;
using ::pineforge::detail::kStarted;
using ::pineforge::detail::kTradeNames;
using ::pineforge::detail::list_rows;
using ::pineforge::detail::LiveMemory;
using ::pineforge::detail::Living;
using ::pineforge::detail::machine_files;
using ::pineforge::detail::MemoryParts;
using ::pineforge::detail::MemoryRun;
using ::pineforge::detail::name_block;
using ::pineforge::detail::name_bytes;
using ::pineforge::detail::node_bytes;
using ::pineforge::detail::OpenPlace;
using ::pineforge::detail::plus;
using ::pineforge::detail::renewed_slots;
using ::pineforge::detail::round_slots;
using ::pineforge::detail::text_block;
using ::pineforge::detail::text_heap;
using ::pineforge::detail::times;
using ::pineforge::detail::turn_bytes;

// Request places of a module that does not name them all.
constexpr std::uint64_t kMostPlaces = 64;
// The most that a PeriodsInHand holds, but for the few of the exchange's bars in which a chart has none.
constexpr std::uint64_t kMostPeriods = 3;
// The longest name of a time zone.
constexpr std::size_t kZoneChars = 32;

// A list that orders share: one block for its counters and itself, one for its
// rows, and with each of them two words that the allocator adds and its head.
template<class T>
constexpr std::uint64_t shared_list(std::uint64_t rows) noexcept {
    return plus(sizeof(std::vector<T>) + 6 * sizeof(void*) + 2 * LiveMemory::head_bytes, times(rows, sizeof(T)));
}

using Version = std::uint32_t (*)();
using Receipt = int (*)(pf_strategy_t, char*, std::size_t, std::size_t*, char*, std::size_t);

// A document of the compiled module, or nothing when the module has none or
// has one that this reader cannot follow.
std::optional<Json> stated(const BacktestEngine& host, const std::string& name,
                           Version linked_version, Receipt linked_receipt) {
    using ::pineforge::detail::strategy_module_symbol;
    const auto version = strategy_module_symbol(host, (name + "_api_version").c_str(), linked_version);
    const auto read = strategy_module_symbol(host, (name + "_receipt").c_str(), linked_receipt);
    if (!version || version() != 1 || !read) return {};
    const pf_strategy_t handle = const_cast<BacktestEngine*>(&host); // only compared with null
    std::size_t needed = 0, written = 0;
    if (read(handle, nullptr, 0, &needed, nullptr, 0) != PF_SETTINGS_BUFFER_TOO_SMALL
        || needed < 2 || needed > 1024 * 1024) return {};
    std::vector<char> text(needed, '\1'); // The exporter must write the terminating NUL.
    if (read(handle, text.data(), text.size(), &written, nullptr, 0) != PF_SETTINGS_OK
        || written != needed || text.back() != '\0') return {};
    try {
        auto document = live::parse_json(std::string_view(text.data(), written - 1));
        if (document.at("version").integer<unsigned>() == 1) return document;
    } catch (const std::runtime_error&) {}
    return {};
}

const Json* child(const Json* row, const char* key) {
    return row && row->kind == Json::Kind::Object ? row->find(key) : nullptr;
}

// The word in a field; empty when the module leaves the field open.
std::string_view word(const Json& row, const char* key) {
    const auto* field = child(&row, key);
    return field && (field->kind == Json::Kind::String || field->kind == Json::Kind::Bool)
        ? std::string_view(field->value) : std::string_view();
}

// The number in a field; nothing when the module leaves the field open.
std::optional<std::uint64_t> number(const Json* row, const char* key) {
    const auto* field = child(row, key);
    if (!field || field->kind != Json::Kind::Number) return {};
    try {
        return field->integer<std::uint64_t>();
    } catch (const std::runtime_error&) {
        return {};
    }
}

struct OrderSites {
    bool stated = false;
    std::uint64_t entries = 0, orders = 0, exits = 0, closes = 0;
    std::uint64_t made_closes = 0; // closes whose id is not a literal one
    bool opening_ids = true;  // every entry and order has a literal id
    bool ids = true;          // and so has every close
    bool exit_ids = true;     // every exit has a literal id and from_entry
    bool straight = true;     // each strategy.order runs once a calculation
    bool comments = false;    // an opening call has a comment
    bool made = false;        // an id or a comment is put together as the script runs
};

OrderSites order_sites(const BacktestEngine& host) {
    const auto document = stated(host, "strategy_order_shapes",
        PF_LINKED(detail::strategy_order_shapes_api_version), PF_LINKED(detail::strategy_order_shapes_receipt));
    const auto* calls = child(document ? &*document : nullptr, "calls");
    const auto* unmodeled = child(document ? &*document : nullptr, "unmodeled");
    if (!calls || calls->kind != Json::Kind::Array || (unmodeled && !unmodeled->items.empty())) return {};
    OrderSites sites;
    for (const auto& call : calls->items) {
        const auto kind = word(call, "call"), comment = word(call, "comment");
        const bool literal = word(call, "id") == "literal";
        sites.made = sites.made || (!comment.empty() && comment != "absent" && comment != "literal");
        if (kind == "entry" || kind == "order") {
            ++(kind == "entry" ? sites.entries : sites.orders);
            sites.opening_ids = sites.opening_ids && literal;
            sites.comments = sites.comments || comment != "absent";
            if (kind == "order") sites.straight = sites.straight && word(call, "context") == "straight";
        } else if (kind == "exit") {
            // The generator calls a written from_entry "named" and an open one "global".
            const auto from = word(call, "from_entry");
            ++sites.exits;
            sites.exit_ids = sites.exit_ids && literal && (from == "named" || from == "global"
                                                           || from == "literal" || from == "absent");
        } else if (kind == "close" || kind == "close_all") {
            ++sites.closes;
            if (literal || kind == "close_all") continue;
            ++sites.made_closes;
            sites.ids = false;
        } else if (kind != "cancel" && kind != "cancel_all") {
            return {};
        }
    }
    sites.ids = sites.ids && sites.opening_ids;
    sites.made = sites.made || !sites.ids || !sites.exit_ids;
    sites.stated = true;
    return sites;
}

// The longest id that the script makes, when its module proves one.
std::optional<std::uint64_t> longest_id(const BacktestEngine& host) {
    const auto document = stated(host, "strategy_id_sites",
        PF_LINKED(detail::strategy_id_sites_api_version), PF_LINKED(detail::strategy_id_sites_receipt));
    return number(child(child(document ? &*document : nullptr, "strategy"), "ids"), "maxBytes");
}

// What the script keeps beside its orders. A module without this document
// makes texts of any length as it runs, and its lists are not counted.
struct MemorySites {
    std::optional<std::uint64_t> longest_label, longest_pattern;
    bool labels_made = false; // the module has this document and says that a label has no longest one
    bool session_texts_made = true;
    bool lists_left_out = true; // the script's own objects, the texts in a list, or no document
    std::uint64_t list_bytes = 0;
};

// `again`: the settings of this run let the script calculate a bar again. The
// module only knows what the script itself declares.
MemorySites memory_sites(const BacktestEngine& host, bool again) {
    const auto document = stated(host, "strategy_memory_sites",
        PF_LINKED(detail::strategy_memory_sites_api_version), PF_LINKED(detail::strategy_memory_sites_receipt));
    MemorySites sites;
    if (!document) return sites;
    sites.longest_label = number(&*document, "longest_label");
    sites.labels_made = !sites.longest_label;
    sites.longest_pattern = number(&*document, "longest_pattern");
    sites.session_texts_made = word(*document, "session_texts_made") != "false";
    const auto* lists = child(&*document, "lists");
    if (!lists || lists->kind != Json::Kind::Array) return sites;
    const bool recalculates = again || word(*document, "recalculates") != "false";
    bool left_out = word(*document, "lists_in_objects") != "false";
    // Where this run ends a list. Without an end one counts at the usual end.
    const auto end = NativeExecutionConsumer::bound(host).list_limits().array.maximum();
    const auto longest = end ? end : kScriptListLimits.array_elements;
    std::uint64_t bytes = 0, largest = 0;
    for (const auto& list : lists->items) {
        const auto element = number(&list, "bytes"), history = number(&list, "history");
        if (!element || !history) return sites;
        // A list that grew has up to twice the room. A second calculation
        // keeps one more copy of a var list, and one to undo it.
        const auto copies = plus(2, *history, recalculates && word(list, "var") != "false" ? 2 : 0);
        const auto rows = times(*element, longest);
        bytes = plus(bytes, times(rows, copies));
        largest = std::max(largest, rows);
        left_out = left_out || word(list, "text") != "false";
    }
    sites.lists_left_out = left_out;
    sites.list_bytes = plus(bytes, largest); // the old block of the list that grows
    return sites;
}

// Every request place has rows in the table of request callers, whatever it
// reads. One that the script lowers at run time can become several.
std::uint64_t request_places(const BacktestEngine& host) {
    constexpr std::uint64_t most = 64; // of a module that does not name them all
    const auto document = stated(host, "strategy_capabilities",
        PF_LINKED(detail::strategy_capabilities_api_version), PF_LINKED(detail::strategy_capabilities_receipt));
    const auto* sites = child(document ? &*document : nullptr, "requests");
    if (!sites || sites->kind != Json::Kind::Array) return most;
    std::uint64_t places = sites->items.size();
    for (const auto& site : sites->items) {
        const auto feed = word(site, "feed");
        if (feed.empty() || feed == "unpinned") places = std::max(places, most);
    }
    return places;
}

} // namespace

void PineMemoryPlan::count(const void* owner, const MemoryRun& run, MemoryParts& parts) {
    const auto& host = *static_cast<const PineStrategyHost*>(owner);
    const auto sites = memory_sites(host, !one_calculation(host));
    parts.fixed = plus(parts.fixed, sizeof(PineStrategyHost), sizeof(OrderLink::Run),
                       native_calendar::kept_calendar_bytes(kSessionChars, sites.session_texts_made));
    if (sites.session_texts_made) parts.open |= OpenPlace::session_texts;
    // The lots that are open where the input ends are marked there. In a live run that is at each bar, and
    // a fill behind it copies the marks of the lots that it leaves.
    parts.fixed = plus(parts.fixed, 2 * NativeExecutionConsumer::lot_marks_bytes());
    // A setting that comes while the run works waits for its end. The kernel counts those that wait in
    // memory, and this is for the others, which go to a file.
    parts.fixed = plus(parts.fixed, SettingEdits::stream_bytes());
    // The script's own machine and the calls before it have eleven pools, and what the script asks about its
    // timeframe has a block. The hours of a symbol are also asked about as if they were open on every day, and
    // for that each of them has a second memory of days beside its kept calendar (hours_on_any_day).
    const auto hours = [](const auto& symbol) {
        return std::uint64_t{1} + !symbol.regular_hours.empty() + !symbol.extended_hours.empty();
    };
    auto asked = hours(host.syminfo_);
    for (const auto& symbol : host.symbol_facts_) asked += hours(symbol.second);
    parts.fixed = plus(parts.fixed, 11 * sizeof(order_machine::storage::Pool), sizeof(detail::TimeframeChangeState),
                       times(asked, native_calendar::day_memory_bytes(kSessionChars)));
    parts.pattern_bytes = sites.longest_pattern;
    parts.list = sites.list_bytes;
    if (sites.lists_left_out) parts.open |= OpenPlace::lists;
    positions_and_orders(host, run, sites.longest_label, sites.labels_made, parts);
    feeds(host, parts);
    requests(host, run, parts);
    if (host.config_.calc_on_every_history_tick) {
        // The symbol need not be set yet, so a shorter text counts as a usual one.
        const auto bar = HistoryTickRows::most_for_a_bar(
            std::max(host.syminfo_.session.size(), kSessionChars),
            std::max(host.syminfo_.timezone.size(), kZoneChars));
        parts.bar_text = bar.text;
        parts.bar_rows = plus(bar.rows, bar.text);
    }
    parts.fixed = plus(parts.fixed, PineStrategyHost::RequestCallerIds::bytes(request_places(host)));
}

bool PineMemoryPlan::one_calculation(const PineStrategyHost& host) noexcept {
    const auto fills = host.override_.calc_on_order_fills;
    return !host.config_.calc_on_every_history_tick
        && !(fills >= 0 ? fills != 0 : host.config_.calc_on_order_fills);
}

// The words of the calls: a note for each order, call and lot, which names an id and a comment and
// can keep a quantity, and each comment by itself, three for the prices of an exit. A number that
// nothing names any more goes to the next new word. The link looks for these numbers (renew_notes)
// after as many new words as all that stands, or half of all numbers, and the calculation before
// the look can still add all of its calls. So the numbers grow to twice the words that stand
// together with those of one calculation.
std::uint64_t PineMemoryPlan::note_files(const Living& all) noexcept {
    const auto calls = plus(all.orders, all.terms), comments = plus(calls, times(2, all.terms));
    const auto notes = plus(calls, all.lots), texts = plus(comments, all.lots);
    const auto fresh = std::max<std::uint64_t>(
        OrderLink::Run::least_words,
        std::max(plus(notes, texts, calls, comments), plus(calls, all.lots, all.exits)));
    const auto noted = plus(notes, fresh, calls), told = plus(texts, fresh, comments);
    constexpr std::uint64_t quantity = sizeof(QuantityIntent) + alignof(QuantityIntent);
    constexpr std::uint64_t text_row = 32; // memlink_a::TextNumbers
    return plus(times(list_rows(noted), sizeof(OrderLink::Run::Notes::Record)),
                times(index_slots(noted, false).all, order_machine::storage::Index<std::size_t>::slot_bytes),
                times(noted, plus(quantity, times(2, all.letters))),
                times(index_slots(told, false).all, text_row), times(told, all.letters));
}

// What stands between the script's calls and the order machine, in work files, as if no row of it
// were in memory (orders/call.hpp, order_link_run.hpp, memlink_a.hpp).
std::uint64_t PineMemoryPlan::link_files(const Living& all) noexcept {
    using Run = OrderLink::Run;
    using order_machine::Ticket;
    using order_machine::storage::Index;
    using order_machine::storage::Text;
    using pine::orders::Desk;
    using pine::orders::Sender;
    const auto renewed = [](std::uint64_t rows, std::uint64_t slot) { return times(renewed_slots(rows), slot); };
    const auto turns = plus(all.orders, all.exits);
    // The desk's rows for an order, which it also finds by its name, for a call, for an exit with
    // its prices and for a lot. Two more indexes know who has sent what a bar fills, and the calls
    // that one call takes back.
    const auto desk = plus(
        renewed(all.orders, Desk::call_slot_bytes + Index<Ticket>::slot_bytes),
        renewed(all.terms, Desk::call_slot_bytes), renewed(all.exits, Desk::exit_slot_bytes),
        renewed(all.lots, Index<Sender>::slot_bytes),
        times(round_slots(turns), Index<Sender>::slot_bytes),
        times(round_slots(all.terms), Index<>::slot_bytes),
        times(times(3, all.letters), plus(all.orders, all.terms)));

    // The requests as they were placed, each in two indexes. An exit has two prices at work. One
    // that waits for its order has three in a list, and each calculation puts its new ones in order
    // before they join it. What stands counts twice in this file too (kept_rows).
    const auto accepted = [](std::uint64_t rows) {
        return plus(times(kept_rows(rows), sizeof(memlink_a::Accepted::Record)),
                    times(index_slots(rows, true).last, 2 * 2 * 2 * sizeof(Ticket)));
    };
    const auto legs = times(3, all.children);
    const auto placed = plus(
        accepted(all.orders), accepted(plus(times(2, all.exits), legs)),
        times(plus(kept_rows(legs), times(2, legs)), sizeof(Run::Pending::Row)),
        times(round_slots(all.terms), Index<>::slot_bytes),
        // A trail that starts in the fill of its order is told after that fill.
        renewed(all.orders, Index<order_machine::storage::Range<Text>>::slot_bytes),
        times(all.children, plus(kPlacedExit + kStarted + 4 * sizeof(Text), times(2, all.letters))),
        // The other orders of a group that one call takes back, by name, and all orders that wait
        // before a cancel of all.
        times(list_rows(all.orders), sizeof(Text) + 2 * sizeof(Ticket)), times(all.orders, all.letters));

    // Where each lot stands in the list of open lots, and the names in their rows when the run ends
    // with them open. The list itself is in memory and counts there.
    const auto lots = plus(renewed(all.lots, Index<Run::Opening>::slot_bytes),
                           times(times(all.lots, 8), all.letters));
    // One fill can close all lots, and more follow before their rows are matched with the host's.
    // Behind each fill stands the position, too.
    const auto settled = plus(times(list_rows(plus(all.lots, turns)), sizeof(order_machine::Account::Closed)),
                              times(list_rows(turns), sizeof(Run::Position)));
    return plus(desk, placed, lots, settled, note_files(all));
}

void PineMemoryPlan::positions_and_orders(const PineStrategyHost& host, const MemoryRun& run,
                                          std::optional<std::uint64_t> longest_label, bool labels_made,
                                          MemoryParts& parts) {
    const auto sites = order_sites(host);
    const auto longest = longest_label ? longest_label : longest_id(host);
    parts.label_bytes = longest.value_or(kIdBytes);
    if (!longest_label && (!longest || !sites.stated || sites.comments)) parts.open |= OpenPlace::labels;
    // The script's longest name, and the longest that the engine makes for a close.
    const auto name = name_block(parts.label_bytes);
    const std::uint64_t close_letters = pine::orders::close_id(std::numeric_limits<std::size_t>::max()).size();
    const auto close_name = name_block(close_letters);
    const auto& set = host.override_;
    const auto& declared = host.config_;

    // A site replaces its own waiting order, but a name that the script makes
    // up waits for itself. The account keeps one more call of its own. A limit
    // that was set for the run counts whole: no order goes above it, and no
    // name of an exit.
    const auto limit = set.max_unfilled_orders >= 0
        ? static_cast<std::uint64_t>(set.max_unfilled_orders) : declared.max_unfilled_orders;
    const bool told = set.max_unfilled_orders >= 0
        || declared.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders;
    const auto made = told ? limit : std::min(limit, kMostMade);
    const bool literal_ids = sites.stated && sites.ids;
    const bool literal_openings = sites.stated && sites.opening_ids;
    if (!literal_ids && limit > made) parts.open |= OpenPlace::orders;
    const auto waiting = plus(1, literal_ids
        ? std::min(limit, plus(sites.entries, sites.orders, sites.closes)) : made);
    const auto closing = sites.stated && !sites.made_closes ? sites.closes : waiting;
    // With each order go its level and its places in the table that finds the orders of a
    // name. One price can reach the stops of all that have a limit too, and lists them. A fill
    // that ends a lot lists the closes that it has to ask. An order and an exit can each be the
    // member of a group. Until the calculation that placed the order is over, its request
    // stands beside it, with a row in a list. So does an order at market whose place a later call
    // of its id has taken: one for each site, or two for a site in a loop.
    const auto earlier = times(2, plus(sites.entries, sites.orders, sites.closes));
    const auto orders = plus(
        times(growing_slots(waiting), order_machine::OrderQueue::row_bytes + sizeof(order_machine::Band)
                                          + 4 * sizeof(std::size_t) + sizeof(void*)),
        times(waiting, plus(order_machine::Machine::member_bytes(),
                            sizeof(native_order::RequestDefinition) + 20 * sizeof(void*))),
        times(growing_slots(earlier), order_machine::Machine::earlier_bytes()));
    const auto order_names = plus(times(times(waiting, 4), name), times(times(closing, 2), close_name),
                                  times(times(earlier, 3), std::max(name, close_name)));

    // Pyramiding is checked when an entry is placed, so a full position can
    // still take every entry that waits. strategy.order ignores pyramiding: a
    // call adds one lot a calculation, and any number where it is in a loop.
    const auto entries = static_cast<std::uint64_t>(
        std::max(1, set.pyramiding >= 0 ? set.pyramiding : declared.pyramiding));
    const bool any_number = !sites.stated
        || (sites.orders && !(sites.straight && one_calculation(host)));
    const auto placed = times(sites.orders, plus(run.bars, 1));
    if (any_number || placed > kMostMade) parts.open |= OpenPlace::lots;
    parts.lots = plus(entries, std::max<std::uint64_t>(1, literal_openings ? sites.entries : made),
                      any_number ? kMostMade : std::min(placed, kMostMade));

    // An exit site keeps one exit on every lot that it covers, and its own
    // terms. Names that the script makes up count once, on whatever lots.
    const auto exits = sites.stated ? sites.exits : 1;
    if (!sites.stated || !sites.exit_ids) {
        parts.made_exits = std::max(told ? limit : 0, kMostMade);
        parts.open |= OpenPlace::lot_exits;
        if (!told) parts.open |= OpenPlace::covers;
    }
    // Where every lot is closed by itself, each close site and the account's own
    // call put an exit on it too, beside the others. With the oldest lot first
    // each of them is one order. A margin that nobody set is not 0.
    const bool each_lot = set.close_entries_rule >= 0 ? set.close_entries_rule != 0
                                                      : declared.close_entries_rule_any;
    const bool margin_call = declared.margin_long != 0 || declared.margin_short != 0;
    const auto closes = each_lot ? plus(sites.stated ? sites.closes : 1, margin_call) : 0;
    // A close under a name that the script makes up can be a call of its own for every lot.
    const auto close_calls = each_lot
        ? std::min(limit, times(sites.stated ? sites.made_closes : 1, parts.lots)) : 0;
    const auto on_lot = plus(exits, closes);
    parts.cuts = plus(on_lot, 1);
    // `priced`: the exits on lots that have prices of their own, `calls`: where they come from.
    const auto lots = parts.lots, calls = plus(exits, parts.made_exits, 1);
    const auto priced = plus(times(lots, exits), parts.made_exits);
    const auto standing = plus(priced, times(lots, closes)), terms = plus(calls, closes, close_calls);
    const auto held = plus(
        // Beside its own rows a lot has one in the list of those that a look has found, and
        // one in the list of those that have left.
        times(growing_slots(lots), sizeof(order_machine::Lot) + sizeof(order_machine::Account::Lot)
                                   + sizeof(OrderLink::Run::ListedLot) + 2 * sizeof(order_machine::Ticket)),
        // The lots whose exits are due for a look, and rows of as many that have left.
        times(growing_slots(plus(times(lots, 2), 8)), sizeof(std::uint64_t)),
        // A list at rest has under two slots a row. The extra lot pays for
        // the one list that grows.
        times(plus(lots, 1), plus(times(on_lot, 2 * sizeof(order_machine::Exit)), LiveMemory::head_bytes)),
        times(growing_slots(parts.made_exits), sizeof(order_machine::Exit)),
        // An exit works at two prices at most, a limit and a stop.
        times(standing, order_machine::Machine::member_bytes(2)),
        times(growing_slots(terms), sizeof(order_machine::Cover)),
        // A table finds the rows of a name. It has at most four places a row, for a
        // moment the old table beside it, and the next row of each.
        times(growing_slots(plus(lots, terms)), 3 * sizeof(std::size_t)),
        // A number for each exit and each call tells a cancel if one can have its name.
        times(growing_slots(plus(standing, terms)), sizeof(std::uint32_t)),
        // What a fill or a cancel has ended is listed until its label has gone too. A
        // trail that looks at a price has a row of four numbers, and the limit of an exit
        // that a price has reached has one of eight.
        times(growing_slots(plus(standing, waiting)), (2 + 4 + 8) * sizeof(order_machine::Ticket)),
        times(growing_slots(terms), sizeof(order_machine::Ticket) + sizeof(order_machine::Name)),
        // An exit has room for its prices and for two legs. More legs are a list,
        // that of its terms or of older ones. One call at a time has both the
        // old and the new list.
        times(plus(priced, calls, 1), shared_list<order_machine::Leg>(6)),
        // The exits that have traded on a lot, until it is looked at again. The
        // first two have room in the lot.
        times(lots, shared_list<order_machine::Ticket>(growing_slots(on_lot))),
        times(growing_slots(parts.made_exits), sizeof(order_machine::Ticket)),
        // The trades of one fill that closes all lots, each with what the account has booked
        // for it, and the lists for a script that looks over what waits: its orders, and what
        // each exit claims.
        times(lots, sizeof(PineStrategyHost::NativeSettlementStage::Slice)),
        times(waiting, 2 * sizeof(std::size_t)),
        times(growing_slots(standing), sizeof(OrderLink::Run::BookIndex::Claim)));
    // The id of a lot, four names with each exit and its terms, and the id that each call that
    // has ended was meant for. A close has two of the engine's. An exit that has its turn at a
    // price is copied for it with its names.
    const auto names = plus(
        times(name, plus(lots, times(4, plus(times(2, standing), terms)), terms)),
        times(times(2, close_name), plus(times(times(2, lots), closes), closes, close_calls)));
    const auto turns = turn_bytes(plus(waiting, standing));
    parts.order_tables = plus(orders, turns);
    parts.lot_tables = held;
    parts.names = plus(order_names, names);
    parts.position = names;
    // An order that this calculation has placed has two texts in its request.
    parts.order = plus(order_names, times(times(waiting, 2), text_block(parts.label_bytes)));

    // What the same orders, lots and exits have in work files. Every order can open a lot with all
    // of its exits. A close by itself on a lot has the engine's id, which can be the longest name.
    Living all;
    all.orders = waiting;
    all.lots = lots;
    all.exits = standing;
    all.children = plus(times(waiting, exits), parts.made_exits); // no close waits for an order
    all.terms = terms;
    all.letters = closes || sites.made_closes ? std::max(parts.label_bytes, close_letters) : parts.label_bytes;
    all.texts = all.letters;
    parts.live_files = plus(machine_files(all), link_files(all));

    // A closed trade leaves its names. Short ones have room in its row. The machine also keeps the
    // name of a lot that the script makes up. With a report sink the row and its four names go back
    // when it has published them, unless the script can read them again.
    const bool names_made = !sites.stated || sites.made || labels_made;
    const auto label = text_heap(parts.label_bytes);
    parts.trade_names = longest || names_made ? times(kTradeNames, label) : 0;
    if (names_made) parts.trade_names = plus(parts.trade_names, name_bytes(parts.label_bytes));
    if (host.trade_history_streamable() && !::pineforge::detail::strategy_reads_history_by_index(host))
        parts.trade_returned = plus(TradeLedger::kRecordBytes, parts.trade_names ? times(4, label) : 0);
}

order_machine::Machine* PineMemoryPlan::book(void* owner) noexcept {
    auto& run = *static_cast<PineStrategyHost*>(owner)->link_.run_;
    return run.long_names ? &run.machine : nullptr;
}

void PineMemoryPlan::feeds(const PineStrategyHost& host, MemoryParts& parts) {
    const auto& consumer = NativeExecutionConsumer::bound(host);
    auto& feed = parts.feed;
    // The installed copies. A lent feed has only its names here.
    feed = plus(feed, ::pineforge::detail::feed_heap_bytes(host.symbol_feeds_),
                host.symbol_feed_views_.resident_bytes());
    if (!host.symbol_feed_views_.empty()) {
        const auto directory = consumer.report_scratch_directory(host).size();
        feed = plus(feed, times(2, text_heap(directory)));
    }
    for (const auto& one : host.symbol_feeds_) // named once more while a run starts
        parts.fixed = plus(parts.fixed, sizeof(one), heap_bytes(one.instrument), heap_bytes(one.tf));
    // As long as the run has these feeds the host has a list of their names, one window of it in memory.
    if (!host.symbol_feeds_.empty()) parts.fixed = plus(parts.fixed, sizeof(PineStrategyHost::FeedNames));
    // The curve that the last run went without. The next one can take it, with as many
    // copies as the kernel counts of its own.
    if (host.unused_rates_) {
        const auto& curve = host.unused_rates_->second;
        feed = plus(feed, heap_bytes(curve.effective_from_ms), heap_bytes(curve.account_per_quote),
                    times(times(curve.effective_from_ms.size(), 4), sizeof(std::int64_t) + sizeof(double)));
    }

    // Trading days are pairs of times. A list at rest has under two slots a day.
    constexpr std::uint64_t day = 2 * sizeof(SessionDates::value_type);
    // So are the openings that only the bars tell: one for each listed holiday
    // or special day, and one for each time that the evening beside a weekend
    // changes, where the hours open on both. Those changes are not known before
    // the run. This many are one a week for over nineteen years.
    constexpr std::uint64_t changes = 1024;
    const auto openings = [&](const auto& symbol, const std::string& hours) {
        const auto calendar = hours.find(',') == std::string::npos ? std::nullopt
            : native_calendar::parse_session(hours, symbol.timezone, native_calendar::as_written);
        return plus(symbol.session_holidays.size(), symbol.session_corrections.size(),
                    calendar && native_calendar::opens_both_evenings(*calendar) ? changes : 0);
    };
    // The trading days that are kept have copies beside them of what they were told (internal::kept_days_bytes): of so
    // many symbols at most, so the longest lists stand for each. A row on the list has its date there, too, in a list
    // that has grown. The kernel counts the single dates of the chart's own symbol.
    constexpr std::uint64_t row_beside = sizeof(SessionDates::value_type) + 2 * sizeof(std::int64_t);
    std::uint64_t beside = 0;
    using Facts = decltype(host.symbol_facts_);
    for (const auto& [key, facts] : host.symbol_facts_) {
        auto dates = plus(heap_bytes(facts.session_corrections), heap_bytes(facts.session_holidays));
        for (const auto& correction : facts.session_corrections) dates = plus(dates, heap_bytes(correction.second));
        feed = plus(feed, node_bytes<Facts>, heap_bytes(key), heap_bytes(facts.canonical),
                    heap_bytes(facts.type), heap_bytes(facts.country), heap_bytes(facts.timezone),
                    heap_bytes(facts.session), heap_bytes(facts.regular_hours),
                    heap_bytes(facts.extended_hours), heap_bytes(facts.currency),
                    heap_bytes(facts.pro_name), dates);
        for (const auto& [name, text] : facts.others)
            feed = plus(feed, node_bytes<decltype(facts.others)>, heap_bytes(name), heap_bytes(text));
        if (facts.calendar)
            feed = plus(feed, node_bytes<Facts>, times(facts.calendar->size(), day));
        feed = plus(feed, times(openings(facts, facts.session), day));
        beside = std::max(beside, plus(dates, times(facts.calendar ? facts.calendar->size() : 0, row_beside)));
    }
    for (const auto& [name, text] : host.chart_texts_)
        feed = plus(feed, node_bytes<decltype(host.chart_texts_)>, heap_bytes(name), heap_bytes(text));
    const auto days = std::max<std::uint64_t>(host.symbol_calendar_.size(),
        static_cast<std::uint64_t>(std::max<long long>(0, host.symbol_calendar_days_)));
    feed = plus(feed, times(plus(days, openings(host.syminfo_, host.syminfo_.session)), day),
                times(std::max(beside, times(days, row_beside)), internal::most_kept_symbols));
    // The bars of a file can be days, weeks or months by themselves (NativeSecurityFeed::own_periods). Or it can cut
    // that list, or without one the days on which the rows trade, about as many as it has bars. Then these are there
    // once more (NativeSecurityFeed::cut_days).
    for (const auto& own : host.native_security_feeds_)
        if (calendar_period_for(own.tf) != CalendarPeriod::NONE)
            feed = plus(feed, times(plus(std::max<std::uint64_t>(days, own.bars.size()), 1),
                                    sizeof(SessionDates::value_type)));
    for (const auto* field : {host.symbol_calendar_opens_.get(), host.symbol_calendar_closes_.get()})
        if (field) feed = plus(feed, sizeof(*field), field->resident_bytes());

    // The pairs of currencies. One of them can be the account's rate: the run
    // then holds five more copies, as many as of a series without names.
    std::uint64_t rates = 0;
    feed = plus(feed, heap_bytes(host.currency_pairs_));
    for (const auto& pair : host.currency_pairs_) {
        feed = plus(feed, heap_bytes(pair.from), heap_bytes(pair.to),
                    heap_bytes(pair.rates.effective_from_ms),
                    heap_bytes(pair.rates.account_per_quote));
        rates = std::max<std::uint64_t>(rates, pair.rates.effective_from_ms.size());
    }
    feed = plus(feed, times(times(rates, 5), sizeof(std::int64_t) + sizeof(double)));

    // Recorded series lie on disk behind their windows.
    if (host.series_accounting_) feed = plus(feed, host.recorded_series_resident_bytes());
    const auto window = consumer.cache_policy_config().recorded_series_pages.capacity_bytes;
    for (const auto& series : host.recorded_series_)
        feed = plus(feed, series.second.cache_capacity_override.value_or(window));
    // The chart's own bars are a copy in memory.
    feed = plus(feed, heap_bytes(host.chart_bars_.copied()));
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // A finer feed is lent or copied. The first one has two columns behind windows
    // beside it: its first and last bar of each chart row.
    feed = plus(feed, heap_bytes(host.aux_security_bars_.copied()));
    if (host.aux_security_finer_feed_)
        feed = plus(feed, heap_bytes(host.aux_security_finer_feed_->bars()));
    if (!host.aux_security_bars_.empty())
        feed = plus(feed, times(2, plus(consumer.host_windows().feed_window_bytes,
            2 * ::pineforge::detail::FeedProjection<std::size_t>::transfer_workspace_bytes())));
#endif
}

void PineMemoryPlan::requests(const PineStrategyHost& host, const MemoryRun& run,
                              MemoryParts& parts) {
    // Only a chart with rows of its own reads ahead: the run's input, or, where they
    // stand beside a finer input, the chart's own bars.
    const auto input = internal::native_feed_period(run.input_tf);
    const auto script = internal::native_feed_period(run.script_tf);
    const bool beside = host.scheduler_uses_aux_security_feed();
    if (input && script && input != script) {
        if (host.chart_bars_.empty() && !beside) return;
        // The requests have a copy of them, with those that the run makes from its input: at most
        // one for each bar of it. Beside a second feed they can have two more with other stamps.
        const auto chart = plus(host.chart_bars_.size(), run.bars);
        parts.feed = plus(parts.feed, times(chart, (beside ? 3 : 1) * sizeof(Bar)));
        if (beside) parts.chart_rows = chart;
    } else if (beside && calendar_period_for(run.script_tf.empty() ? run.input_tf : run.script_tf)
                             != CalendarPeriod::NONE) {
        // Where the input is the chart itself, one of days, weeks or months can have a copy with other stamps
        // (ChartClock::from_nights).
        parts.feed = plus(parts.feed, times(run.bars, sizeof(Bar)));
    }
    if (!run.bars) return;
    const auto document = stated(host, "strategy_capabilities",
        PF_LINKED(detail::strategy_capabilities_api_version), PF_LINKED(detail::strategy_capabilities_receipt));
    const auto* sites = child(document ? &*document : nullptr, "requests");
    const std::vector<Json> none;
    bool named = sites && sites->kind == Json::Kind::Array;
    std::uint64_t places = 0;
    for (const auto& site : named ? sites->items : none) {
        const auto function = word(site, "function"), feed = word(site, "feed");
        const auto timeframe = word(site, "timeframe");
        // Data of other symbols, lower timeframes, gaps, Heikin-Ashi bars and
        // the chart's own timeframe are read as they come.
        if ((!function.empty() && function != "request.security")
            || (!feed.empty() && feed != "chart" && feed != "unpinned")
            || word(site, "lookahead") == "barmerge.lookahead_off"
            || word(site, "gaps") == "barmerge.gaps_on" || word(site, "heikinashi") == "true"
            || timeframe == "timeframe.period"
            || (script && internal::native_feed_period(timeframe) == script)) continue;
        ++places;
        // A site that the script lowers at run time can have more places.
        named = named && feed == "chart";
    }
    if (!named) places = std::max(places, kMostPlaces);
    parts.request = times(places, times(growing_slots(kMostPeriods),
                                        sizeof(HistoricalSecurityProjection)));
}

} // namespace pineforge::source
