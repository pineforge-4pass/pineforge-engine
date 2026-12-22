#include <orders/entries.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/journal_codec.hpp>
#include <pineforge/native_order_link.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/engine_settlement_stage.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../src/source/order_link_run.hpp"
#include "command_scratch_cache_run_fixture.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cfenv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <system_error>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::order_action { struct TradeWork; }

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    static auto& core(NativeExecutionConsumer& consumer) { return consumer.requests_; }
    static auto& ordinal(NativeExecutionConsumer& consumer) { return consumer.next_timeline_ordinal_; }
    static NativeOrderLink& link(NativeExecutionConsumer& consumer) {
        if (!consumer.orders_) throw std::runtime_error("NOT COMPARED: missing native order book");
        return *consumer.orders_;
    }
};
}
}

namespace pineforge::source {
struct OrderLinkTest {
    static void resume(OrderLink& link) { link.restore(link.snapshot()); }
    static const auto& active(const OrderLink& link) { return *link.run_; }
};
} // namespace pineforge::source

namespace pineforge::detail {
struct TradeLedgerStorageProbe {
    static auto extents(const TradeLedger& ledger) { return ledger.scratch_storage_bytes(); }
    static void one_row(TradeLedger& ledger, std::size_t text) {
        ledger.bind_retained_history([](std::uint64_t bytes) {
            const int fd = ::memfd_create("one-row", MFD_CLOEXEC);
            if (fd < 0) return -1;
            if (::ftruncate(fd, static_cast<off_t>(bytes)) == 0) return fd;
            ::close(fd);
            return -1;
        }, TradeLedger::kRecordBytes + text);
    }
};
} // namespace pineforge::detail

namespace {
using namespace pineforge;
namespace codec = pineforge::detail::journal_codec;
namespace no = pineforge::native_order;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;

std::vector<Bar> prices(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double open = 100 + i % 7;
        bars.push_back({open, open + 3, open - 2, open + 1, 1000, start + 60000LL * i});
    }
    return bars;
}

struct Turns : source::PineStrategyHost {
    explicit Turns(bool read) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1e-8);
        if (read) fixture_retain_all_events();
    }

    static const char* label(int i) { return i % 2 ? "down" : "up"; }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar % 2) return;
        const int order = bar / 2;
        strategy_entry(label(order), order % 2 == 0, absent, absent, 1, "turn");
    }
};

template<class Host>
bool run(Host& host, const std::vector<Bar>& bars) {
    host.run(bars.data(), static_cast<int>(bars.size()));
    if (host.last_error().empty()) return true;
    std::cerr << "NOT COMPARED: expected no error, got " << host.last_error() << '\n';
    return false;
}

template<class Work>
struct Counts : Turns {
    Counts() : Turns(false) {}
    Work work;
    std::uint64_t words = 0;
    std::uint64_t total_words = 0, total_walks = 0, total_texts = 0;
    int measured = 0;
    bool good = true;

    void on_source_bar(const Bar& bar) override {
        Turns::on_source_bar(bar);
        const int index = pine_bar_index();
        if (!(index % 2)) return;
        const int trade = index / 2;
        if (trade > 10) {
            if (closed_trade_count() != static_cast<std::size_t>(trade)) {
                std::cerr << "NOT COMPARED: trades " << closed_trade_count() << '/' << trade << '\n';
                good = false;
                return;
            }
            ++measured;
            total_words += words;
            total_walks += work.label_walks;
            total_texts += work.texts;
            if (words || work.replacements || work.label_walks || work.texts != 3 || work.quotients) {
                std::cerr << "FAIL: trade " << trade << " encoder words " << words
                          << "/0 second stores " << work.replacements << "/0 label walks "
                          << work.label_walks << "/0 texts " << work.texts
                          << "/3 written quotients " << work.quotients << "/0\n";
                good = false;
            }
        }
        work = {};
        words = 0;
    }
};

template<class Work, std::size_t = sizeof(Work)>
bool count_work(Work*) {
    Counts<Work> host;
    const codec::WorkObserver observer{&host, [](void* context, codec::WorkOperation op,
                                                std::uint64_t) noexcept {
        if (op == codec::WorkOperation::encoder_word) ++static_cast<Counts<Work>*>(context)->words;
    }};
    struct Restore {
        const codec::WorkObserver* before;
        Work* previous;
        ~Restore() {
            Work::active = previous;
            codec::set_work_observer(before);
        }
    } restore{codec::set_work_observer(&observer), std::exchange(Work::active, &host.work)};
    const bool completed = run(host, prices(402));
    if (!completed || host.measured != 190) {
        std::cerr << "NOT COMPARED: measured trades " << host.measured << "/190\n";
        return false;
    }
    std::cout << "trades " << host.measured << " words " << host.total_words
              << " walks " << host.total_walks << " texts " << host.total_texts << '\n';
    return host.good;
}

// Older builds can produce the same digest rows without the counting hook.
[[maybe_unused]] bool count_work(...) {
    std::cerr << "NOT COMPARED: expected trade work observer, found none\n";
    return false;
}

using Bytes = std::vector<std::byte>;
Bytes encode(const no::CommandEvent& event) {
    const auto source = no::encode_journal_record(event);
    Bytes bytes(source.size());
    if (bytes.empty() || source.read(0, {bytes.data(), bytes.size()}) != detail::ScratchStatus::ok)
        throw std::runtime_error("NOT COMPARED: expected complete journal bytes, read failed");
    return bytes;
}

struct Reader : Turns {
    Reader() : Turns(true) {}
    struct Reading {
        std::uint64_t ordinal;
        Bytes bytes;
    };
    std::vector<Reading> saved;
    std::vector<std::array<double, 4>> samples;
    no::RequestHandle last{};
    int delayed = 0;

    static void require(bool ok, const char* reason) {
        if (!ok) throw std::runtime_error(reason);
    }

    const NativeMarketEvent& next(const std::vector<NativeMarketEvent>& rows) const {
        require(rows.size() == 1 && rows.front().command.has_value(),
                "NOT COMPARED: expected one new command, got a different range");
        return rows.front();
    }

    static no::DefinitionRef definition(int order, no::RequestHandle handle, no::Birth birth) {
        auto value = std::make_shared<no::RequestDefinition>();
        value->handle = handle;
        value->birth = birth;
        const bool buy = order % 2 == 0;
        const double size = order ? 2 : 1;
        auto& request = value->request;
        request.call_ordinal = handle.incarnation;
        request.label = label(order);
        request.comment = "turn";
        request.intent = no::Transact{buy ? size : -size};
        request.trigger = no::Market{};
        // The linked book owns queue priority. Its journal carries the
        // request's default priorities, including on the fill.
        return value;
    }

    void keep(const NativeMarketEvent& row, const no::CommandEvent& expected) {
        auto bytes = encode(expected);
        require(encode(*row.command) == bytes, "command differs from the submitted order");
        saved.push_back({row.ordinal, std::move(bytes)});
    }

    void reread(std::size_t first, std::size_t count) const {
        const auto rows = native_order_events(saved.at(first).ordinal - 1);
        require(rows.size() >= count, "NOT COMPARED: fewer commands than saved");
        for (std::size_t i = 0; i < count; ++i) {
            const auto& previous = saved.at(first + i);
            require(rows[i].ordinal == previous.ordinal && rows[i].command
                    && encode(*rows[i].command) == previous.bytes, "journal bytes changed on reread");
            const auto order = (first + i) / 2;
            if ((first + i) % 2 && order) {
                const auto current = excursions(closed_trade(order - 1));
                require(!std::memcmp(current.data(), samples.at(order - 1).data(), sizeof(double) * 4),
                        "trade samples changed after delivery");
            }
        }
    }

    static std::array<double, 4> excursions(const Trade& trade) {
        return {trade.max_runup, trade.max_drawdown, trade.sampled_max_runup, trade.sampled_max_drawdown};
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i % 2) {
            require(saved.size() == static_cast<std::size_t>(i + 1),
                    "NOT COMPARED: missing fill at end of bar");
            reread(i - 1, 2);
            if (i >= 201) {
                reread(i - 201, 2);
                ++delayed;
            }
            return;
        }
        Turns::on_source_bar(bar);
        const auto point = current_execution_point();
        require(point.has_value(), "NOT COMPARED: expected a decision point, got none");
        const auto rows = native_order_events(saved.empty() ? 0 : saved.back().ordinal);
        const auto& row = next(rows);
        const auto& placed = std::get<no::AcceptedEvent>(*row.command);
        require(placed.handle().incarnation > last.incarnation, "order did not take a new place");
        last = placed.handle();
        const auto& decision = point->decision;
        const auto time = std::max(decision.coordinate.effective_time_ms, decision.decision_floor_ms);
        keep(row, no::AcceptedEvent{row.ordinal, definition(i / 2, last, {row.ordinal, time})});
        reread(saved.size() - 1, 1);
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        require(!saved.empty() && saved.size() % 2, "fill without an acceptance");
        const int order = static_cast<int>(saved.size() / 2);
        reread(saved.size() - 1, 1);
        const auto rows = native_order_events(saved.back().ordinal);
        const auto& row = next(rows);
        auto expected = event;
        expected.definition = definition(order, last, {});
        expected.filled_working = order ? 2 : 1;
        expected.opened_units = order % 2 ? -1 : 1;
        expected.closed_units = order ? 1 : 0;
        expected.closed_trade_count = order ? 1 : 0;
        expected.first_trade_index = order ? order - 1 : 0;
        expected.opened_lot_incarnation = last.incarnation;
        if (order) {
            require(closed_trade_count() == static_cast<std::size_t>(order),
                    "NOT COMPARED: missing settled trade in callback");
            samples.push_back(excursions(closed_trade(order - 1)));
        }
        keep(row, expected);
    }
};

bool read_turns() {
    Reader host;
    if (!run(host, prices(402))) return false;
    if (host.saved.size() != 402 || host.delayed != 101) {
        std::cerr << "NOT COMPARED: events " << host.saved.size() << "/402 delayed pairs "
                  << host.delayed << "/101\n";
        return false;
    }
    host.reread(0, host.saved.size());
    return true;
}

// A correction can keep its place before the first publication. Withdrawing
// a later order first must leave the original receipt for the earlier one.
struct Corrected : Turns {
    Corrected() : Turns(true) {}
    no::DefinitionRef first;
    Bytes original;
    bool checked = false;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_order("older", true, 2, 80, absent, {}, 0, "first");
            const auto events = native_order_events(0);
            Reader::require(events.size() == 1 && events.front().command,
                            "NOT COMPARED: expected one provisional placement");
            const auto& placed = std::get<no::AcceptedEvent>(*events.front().command);
            first = placed.definition;
            auto hand = std::make_shared<no::RequestDefinition>();
            hand->handle = first->handle;
            hand->birth = first->birth;
            hand->request.call_ordinal = first->handle.incarnation;
            hand->request.label = "older";
            hand->request.comment = "first";
            hand->request.trigger = no::Limit{80};
            hand->request.intent = no::Transact{2};
            original = encode(no::AcceptedEvent{placed.ordinal, hand});
            Reader::require(encode(placed) == original, "wrong provisional terms");
            strategy_order("older", true, 2, 80, absent, {}, 0, "second");
            strategy_order("younger", false, 1, 150);
            strategy_cancel("younger");
        } else if (pine_bar_index() == 1) {
            strategy_cancel("older");
            const auto events = native_order_events(0);
            Reader::require(events.size() == 4 && events.back().command,
                            "NOT COMPARED: expected two placements and two withdrawals");
            const auto& cancel = std::get<no::CancelledEvent>(*events.back().command);
            Reader::require(encode(no::AcceptedEvent{first->birth.acceptance_ordinal, first}) == original
                && encode(no::AcceptedEvent{cancel.definition->birth.acceptance_ordinal, cancel.definition})
                   == original, "withdrawal did not preserve the original terms");
            checked = true;
        }
    }
    void resume() { source::OrderLinkTest::resume(link_); }
};

bool corrected_terms() {
    Corrected host;
    const auto bars = prices(2);
    if (!host.stream_begin(bars.data(), 1, "1", "1") || !host.first) {
        std::cerr << "NOT COMPARED: expected a first placement, got " << host.last_error() << '\n';
        return false;
    }
    host.resume();
    if (host.stream_push_bar(bars.back()) && host.checked && host.stream_end(false)) return true;
    std::cerr << "FAIL: expected a restored withdrawal, got " << host.last_error() << '\n';
    return false;
}

struct Limited : Turns {
    Limited() : Turns(true) {
        source::StrategyOverrides overrides;
        overrides.max_unfilled_orders = 1;
        set_strategy_override(overrides);
    }
    bool checked = false;
    void on_source_bar(const Bar&) override {
        if (!pine_bar_index()) {
            strategy_order("kept", true, 1, 80);
            return;
        }
        const auto before = native_order_events(0);
        Reader::require(before.size() == 1 && before.front().command,
                        "NOT COMPARED: expected one acceptance before the limit");
        const auto bytes = encode(*before.front().command);
        try {
            strategy_order("extra", true, 1, 79);
        } catch (const std::runtime_error& error) {
            const auto after = native_order_events(0);
            const auto& book = source::OrderLinkTest::active(link_).machine;
            Reader::require(std::string(error.what()) ==
                "max_unfilled_orders: placing this order would make 2 unfilled orders open in the "
                "book, more than the limit of 1" && after.size() == 1 && after.front().command
                && encode(*after.front().command) == bytes && book.orders().size() == 1
                && book.orders().front().terms.key == "kept" && book.accepted_orders.parents() == 1,
                "second placement changed the first order or limit error");
            checked = true;
            return;
        }
        throw std::runtime_error("the second order exceeded the limit without an error");
    }
};

bool placement_limit() {
    Limited host;
    if (!run(host, prices(2))) return false;
    if (!host.checked) std::cerr << "NOT COMPARED: limit refusals 0/1\n";
    return host.checked;
}

bool fine_limit() {
    using namespace pine::orders;
    for (const double limit : {4e-9, 5e-9, 8e-9, 1e12}) {
        Settings settings{1e-9, 1, 1};
        settings.most_units = limit;
        Desk book({1e-9, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
        book.jump(1);
        book.start();
        const auto room = om::whole_step_size(limit, settings.step).steps;
        const auto expected = std::min<om::Steps>(10, room.value_or(10));
        entry(book, settings, {1, 1000, 1, true}, {"small", om::Side::Buy, 1e-8});
        if (book.projected() != expected) {
            std::cerr << "FAIL: limit " << limit << " gave " << book.projected()
                      << '/' << expected << " steps\n";
            return false;
        }
    }
    return true;
}

struct Digest {
    std::uint64_t value = 14695981039346656037ULL;
    void bytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) value = (value ^ p[i]) * 1099511628211ULL;
    }
    template<class T> void add(const T& x) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        bytes(&x, sizeof(x));
    }
    void add(const std::string& text) {
        add(text.size());
        bytes(text.data(), text.size());
    }
    template<class... T> void operator()(const T&... x) { (add(x), ...); }
};

struct History {
    Digest trades, curve, lots, money, events;
    std::size_t count = 0, cancels = 0, calls = 0, legs = 0;
    std::uint64_t ordinal = 0;

    void append(const Trade& r) {
        trades(r.entry_id, r.entry_comment, r.entry_incarnation, r.entry_time, r.entry_bar_index,
               r.exit_id, r.exit_comment, r.exit_time, r.exit_bar_index, r.entry_price, r.exit_price,
               r.qty, r.is_long, r.pnl, r.pnl_pct, r.cumulative_pnl, r.max_runup, r.max_drawdown,
               r.sampled_max_runup, r.sampled_max_drawdown, r.entry_commission, r.exit_commission,
               r.commission, r.exit_from_bracket, r.exit_intent, r.open_at_end, r.close_cause,
               r.closes_before_entry);
    }

    void sample(NativeStrategyHost& host, const pf_equity_point_t& point, double mark) {
        while (count < host.closed_trade_count()) append(host.closed_trade(count++));
        curve(point.time_ms, point.equity, point.open_profit);
        const auto position = host.physical_position();
        lots(position.signed_units, position.average_price, position.lot_count);
        for (const auto& lot : host.native_open_lots(mark))
            lots(lot.ordinal, lot.entry_incarnation, lot.cycle, lot.side, lot.entry_label,
                 lot.entry_comment, lot.entry_time_ms, lot.entry_bar_index, lot.entry_price,
                 lot.signed_units, lot.entry_commission, lot.mark, lot.unrealized_pnl,
                 lot.favorable_excursion, lot.adverse_excursion);
        money(host.live_current_equity(), host.native_marked_equity(mark));
        for (const auto& row : host.native_events(ordinal)) {
            ordinal = row.ordinal;
            if (!row.command) continue;
            const auto& event = *row.command;
            const auto data = encode(event);
            events(row.ordinal, data.size());
            events.bytes(data.data(), data.size());
            cancels += std::holds_alternative<no::CancelledEvent>(event);
            calls += std::holds_alternative<no::MarginCallReceipt>(event);
            if (const auto* accepted = std::get_if<no::AcceptedEvent>(&event))
                legs += std::holds_alternative<no::WaitForApplied>(accepted->request().owner);
        }
    }
};

void spill(BacktestEngine& host) {
    CacheDefaults policy;
    policy.order_cache_bytes = policy.name_cache_bytes = policy.match_cache_bytes = 0;
    policy.output_cache_bytes = policy.lot_cache_bytes = 0;
    policy.ledger_cache_max_bytes = policy.materialized_cache_bytes = 0;
    host.set_cache_policy(policy);
    CacheDefaults::NativeWindows native;
    native.event_cache_bytes = native.order_cache_bytes = native.match_cache_bytes = 0;
    native.lot_cache_bytes = 0;
    policy.apply_native(host, native);
    CacheDefaults::LinkWindows link;
    link.note_window_bytes = link.order_window_bytes = link.lot_window_bytes = 0;
    link.settlement_window_bytes = 0;
    policy.apply_link(host, link);
}

struct ScriptMix final : source::PineStrategyHost {
    ScriptMix() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.margin_long = config.margin_short = 50;
        config.pyramiding = 4;
        config.process_orders_on_close = true;
        config.commission_value = 0.013;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }
    const pf_equity_point_t* point() const { return last_equity_point(); }
    void resume() { source::OrderLinkTest::resume(link_); }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        const double q = 2 + static_cast<int>(bar.close) % 3;
        switch (i % 50) {
        case 0:
            strategy_entry("first", true, absent, absent, q);
            strategy_exit("pair", "first", 110, 91);
            break;
        case 1: strategy_entry("second", true, absent, absent, 3); break;
        case 2: strategy_close("first", "trim", 1); break;
        case 3: strategy_close("first"); break;
        case 4: strategy_exit("guard", "second", 120, absent); break;
        case 5:
            strategy_close("second", {}, absent, absent, false, 1);
            strategy_cancel("guard");
            strategy_close("second", {}, absent, absent, false, 2);
            break;
        case 6: strategy_close_all(); break;
        case 8:
            strategy_order("rest", true, q, 72);
            strategy_order("rest", true, q, 72, absent, {}, 0, "amended");
            strategy_order("stop", true, 1, 89, 102);
            break;
        case 10:
            strategy_cancel("rest");
            strategy_cancel("stop");
            strategy_order("a", true, 1, 108, absent, "either", 1);
            strategy_order("b", true, 1, absent, 104, "either", 1);
            break;
        case 12: strategy_cancel_all(); strategy_close_all(); break;
        case 14: strategy_entry("one", true, absent, absent, q); break;
        case 15:
            strategy_entry("two", true, absent, absent, 2);
            strategy_exit("both", "", 101, 92);
            break;
        case 17: strategy_cancel_all(); strategy_close_all(); break;
        case 44: strategy_close_all(); break;
        case 46:
            if (i == 146)
                strategy_entry("large", true, absent, absent,
                               std::floor(1.8 * live_current_equity() / bar.close));
            break;
        default:
            if (i % 50 >= 18 && i % 50 < 44)
                strategy_entry("turn", i % 2 == 0, absent, absent, q);
        }
    }
};

// Restore the two value snapshots on the same host. Its journal, handles
// and delivery callbacks belong to the run, outside these two snapshots.
struct Book {
    friend constexpr auto book_desk(Book);
    friend constexpr auto book_funds(Book);
};
template<auto desk, auto funds> struct BookFields {
    friend constexpr auto book_desk(Book) { return desk; }
    friend constexpr auto book_funds(Book) { return funds; }
};
template struct BookFields<&NativeOrderLink::machine_, &NativeOrderLink::account_>;

void resume_values(Book book, NativeOrderLink& link) {
    auto orders = link.state();
    auto balances = link.balances();
    (link.*book_desk(book)).restore(std::move(orders));
    (link.*book_funds(book)).restore(std::move(balances));
}

struct NativeMix final : NativeStrategyHost {
    int bar_number = 0;
    no::RequestHandle rest{}, stop{};
    NativeMix() {
        NativeRunSpec spec;
        spec.identity = {"trades", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.ticker = "T";
        spec.tickerid = "TEST:T";
        spec.type = "cfd";
        spec.currency = "USD";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000;
        spec.point_value = spec.account_fx = spec.price_tick = 1;
        spec.quantity_grid = 1;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        spec.event_retention = NativeEventRetention::Full;
        NativeMarginModel margin;
        margin.initial_long = margin.initial_short = 0;
        margin.maintenance_long = margin.maintenance_short = 0.5;
        spec.margin = margin;
        if (configure_native(spec).status != NativeSetupStatus::Applied)
            throw std::runtime_error("NOT COMPARED: expected setup applied, got refusal");
    }
    const pf_equity_point_t* point() const { return last_equity_point(); }
    void resume() {
        auto& consumer = NativeExecutionConsumer::bound(*this);
        resume_values(Book{}, NativeExecutionConsumerProbe::link(consumer));
    }

    static no::Request order(const char* label, no::OrderIntent intent,
                             no::Trigger trigger = no::Market{}) {
        no::Request r;
        r.label = label;
        r.intent = std::move(intent);
        r.trigger = std::move(trigger);
        return r;
    }
    no::RequestHandle send(const no::Request& r) {
        const auto result = submit(r);
        if (!result.handle)
            throw std::runtime_error("NOT COMPARED: expected acceptance, refused " + r.label);
        return *result.handle;
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        const int i = bar_number++;
        const double q = 2 + static_cast<int>(bar.close) % 3;
        switch (i % 50) {
        case 0: {
            const auto entry = send(order("first", no::Transact{q}));
            auto leg = order("target", no::Reduce{no::OwnerOpenedUnits{}}, no::Limit{110});
            leg.owner = no::WaitForApplied{entry};
            leg.group = no::Member{1, 1, no::GroupEffect::Cancel};
            send(leg);
            leg.label = "guard";
            leg.trigger = no::Stop{91};
            leg.group = no::Member{1, 2, no::GroupEffect::Cancel};
            send(leg);
            break;
        }
        case 1: send(order("second", no::Transact{3})); break;
        case 2: send(order("trim", no::Reduce{no::ExplicitUnits{1}})); break;
        case 4: send(order("flat", no::Flatten{})); break;
        case 6:
            rest = send(order("rest", no::Transact{q}, no::Limit{72}));
            stop = send(order("stop", no::Transact{1}, no::StopLimit{102, 89}));
            break;
        case 7: {
            auto amended = order("rest", no::Transact{q}, no::Limit{75});
            amended.comment = "amended";
            const auto change = replace(rest, amended);
            if (!change.successor) throw std::runtime_error("NOT COMPARED: replacement refused");
            rest = *change.successor;
            break;
        }
        case 9: cancel(rest); cancel(stop); break;
        case 44: send(order("flat", no::Flatten{})); break;
        case 46:
            if (i == 146)
                send(order("large", no::Transact{std::floor(1.8 * live_current_equity() / bar.close)}));
            break;
        default:
            if (i % 50 >= 12 && i % 50 < 44) {
                const auto position = physical_position();
                const double target = i % 2 ? -q : q;
                send(order("turn", no::Transact{target - position.signed_units}));
            }
        }
    }
};

std::vector<Bar> mixed_prices(std::uint32_t seed) {
    auto bars = prices(150);
    for (auto& bar : bars) {
        seed = seed * 1664525u + 1013904223u;
        bar.open = 100 + (seed >> 29) % 3;
        bar.close = 100 + (seed >> 24) % 3;
        bar.high = 105;
        bar.low = 97;
    }
    bars[148].low = bars[148].close = 45;
    bars[149].open = 45;
    bars[149].low = 44;
    return bars;
}

using Checkpoints = std::array<std::array<std::uint64_t, 6>, 3>;

template<class Host>
Checkpoints mix(const char* name, std::uint32_t seed, bool on_disk) {
    Host host;
    if (on_disk) spill(host);
    const auto bars = mixed_prices(seed);
    History log;
    Checkpoints checks{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& bar = bars[i];
        const bool ok = i ? host.stream_push_bar(bar) : host.stream_begin(&bar, 1, "1", "1");
        if (!ok || !host.point() || host.point()->time_ms != bar.timestamp) {
            std::cerr << "NOT COMPARED: " << name << " point "
                      << (host.point() ? host.point()->time_ms : -1) << '/' << bar.timestamp
                      << " error " << host.last_error() << '\n';
            throw std::runtime_error("missing stream point");
        }
        log.sample(host, *host.point(), bar.close);
        if (i % 50 == 2 || i % 50 == 8 || i % 50 == 27) {
            const auto before = host.broker_state_hash();
            host.resume();
            if (before != host.broker_state_hash())
                throw std::runtime_error("broker state changed across restore");
        }
        if ((i + 1) % 50 == 0) {
            auto& row = checks[i / 50];
            row = {log.trades.value, log.curve.value, log.lots.value, log.money.value,
                   log.events.value, host.stream_state_hash()};
            std::cout << name << " seed " << seed << " spill " << on_disk << " bars " << i + 1
                      << " trades curve lots money events state";
            for (auto hash : row) std::cout << ' ' << hash;
            std::cout << '\n';
        }
    }
    if (!host.stream_end()) throw std::runtime_error("stream end: " + host.last_error());
    const bool complete = log.count && log.cancels && log.calls && log.legs;
    std::cout << (complete ? "" : "NOT COMPARED: expected each count positive, got ")
              << name << " trades " << log.count << " cancels " << log.cancels
              << " margin calls " << log.calls << " legs " << log.legs << '\n';
    if (!complete) throw std::runtime_error("missing transactions");
    return checks;
}

bool mixed_runs() {
    for (std::uint32_t seed : {37u, 171u}) {
        const auto script = mix<ScriptMix>("script", seed, false);
        const auto native = mix<NativeMix>("native", seed, false);
        if (script != mix<ScriptMix>("script", seed, true)
            || native != mix<NativeMix>("native", seed, true)) {
            std::cerr << "FAIL: spill moved a digest, seed " << seed << '\n';
            return false;
        }
    }
    return true;
}

// Set the clock at the last usable pair of increments. The test owns
// the core and does not need to alter its declaration.
struct Epoch {
    using Member = std::uint64_t no::WorkingRequestCore::*;
    friend Member field(Epoch);
};
template<Epoch::Member ptr> struct ClockField {
    friend Epoch::Member field(Epoch) { return ptr; }
};
template struct ClockField<&no::WorkingRequestCore::epoch_>;

struct Publication : Turns {
    Publication() : Turns(true) {}
    bool checked = false;
    void on_source_bar(const Bar&) override {
        if (checked) return;
        auto& consumer = NativeExecutionConsumer::bound(*this);
        auto& book = NativeExecutionConsumerProbe::core(consumer);
        auto& ordinal = NativeExecutionConsumerProbe::ordinal(consumer);
        auto& clock = book.*field(Epoch{});
        const auto begin = book.history_end();
        const auto original = clock, next = ordinal, last = book.last_ordinal();
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle = {book.identity(), 1};
        definition->request = NativeMix::order("priced", no::Transact{1}, no::Stop{100});
        no::ActivatedEvent activation;
        activation.definition = definition;
        activation.cursor.point = current_execution_point()->decision.coordinate;
        activation.reached_price = 100;
        no::ExecutionAppliedEvent match;
        match.definition = definition;
        match.cursor = activation.cursor;
        match.remaining_before = no::RemainingProjectionUnits{1};
        match.raw_price = match.resolved_price = 100;

        const auto refuse = [&](auto send, const char* message) {
            const auto before = ordinal, epoch = clock;
            try {
                send();
            } catch (const std::overflow_error& error) {
                Reader::require(std::string(error.what()) == message && clock == epoch && ordinal == before
                                && book.history_end() == begin && book.last_ordinal() == last,
                                "publication refused with different clocks, text or history");
                return;
            }
            throw std::runtime_error("publication accepted an exhausted clock");
        };
        constexpr auto end = std::numeric_limits<std::uint64_t>::max();
        ordinal = end - 1;
        refuse([&] { consumer.publish_refused_match(*this, match); }, "native timeline ordinal exhausted");
        ordinal = next;
        clock = end - 1;
        refuse([&] { consumer.publish_activation(*this, activation); }, "native working-request epoch exhausted");
        clock = original;
        consumer.publish_activation(*this, activation);
        consumer.publish_refused_match(*this, match);
        Reader::require(book.history_end() == begin + 3 && clock == original + 4 && ordinal == next + 3,
                        "two publications must advance four epochs and three ordinals");
        Reader::require(std::get<no::ActivatedEvent>(book.history_at(begin)).ordinal == next
                        && std::get<no::TermsResolvedEvent>(book.history_at(begin + 1)).ordinal == next + 1
                        && std::get<no::MatchRejectedEvent>(book.history_at(begin + 2)).ordinal == next + 2,
                        "activation and refusal published out of order");
        checked = true;
    }
};

bool publication() {
    Publication host;
    if (!run(host, prices(2))) return false;
    if (!host.checked) std::cerr << "NOT COMPARED: publication callbacks 0/1\n";
    return host.checked;
}

bool exhausted(bool epoch) {
    constexpr auto end = std::numeric_limits<std::uint64_t>::max();
    no::WorkingRequestCore book(no::RunIdentity{"end", 1});
    auto& clock = book.*field(Epoch{});
    if (epoch) clock = end - 2;
    std::uint64_t ticket = 1, ordinal = epoch ? 1 : end - 1;
    const auto request = NativeMix::order("last", no::Transact{1});
    const auto result = book.submit(request, 0, ticket, ordinal);
    if (!result.handle || (epoch ? clock : ordinal) != end || book.history_end() != 1) {
        std::cerr << "NOT COMPARED: last clock " << (epoch ? clock : ordinal) << '/' << end
                  << " history " << book.history_end() << "/1\n";
        return false;
    }
    const auto bytes = encode(book.history_at(0));
    const auto previous = clock;
    const auto next = ordinal;
    try {
        book.submit(request, 0, ticket, ordinal);
    } catch (const std::overflow_error& error) {
        const std::string expected = epoch ? "native working-request epoch exhausted"
                                           : "native timeline ordinal exhausted";
        if (error.what() == expected && clock == previous && ticket == 2 && ordinal == next
            && book.history_end() == 1 && book.live().size() == 1
            && book.live().front().handle() == *result.handle
            && encode(book.history_at(0)) == bytes) return true;
        std::cerr << "FAIL: second submit: " << error.what() << " expected " << expected << '\n';
        return false;
    }
    std::cerr << "FAIL: second submit did not refuse an exhausted clock\n";
    return false;
}

bool refused_append() {
    namespace scratch = pineforge::detail;
    using Status = scratch::ScratchStatus;
    constexpr auto page = command_cache_test::page_bytes;
    Bytes space(32 * page);
    scratch::FixedMemoryScratchBacking backing({space.data(), space.size()}, page);
    scratch::CommandScratchStore store{command_cache_test::config(), &backing};
    if (store.status() != Status::ok) {
        std::cerr << "NOT COMPARED: scratch status " << int(store.status()) << "/0\n";
        return false;
    }
    no::WorkingRequestCore book(no::RunIdentity{"append", 1});
    no::bind_journal_codec(book, store);
    auto put = [&](std::uint64_t i, std::size_t text) {
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle = {book.identity(), i};
        definition->birth = {i, start};
        definition->request = NativeMix::order("entry", no::Transact{1});
        definition->request.comment.assign(text, 'x');
        const no::CommandEvent event = no::AcceptedEvent{i, definition};
        return no::append_journal_record(book, no::encode_journal_record(event));
    };
    const auto first = put(1, 4);
    if (first != Status::ok || book.history_end() != 1) {
        std::cerr << "NOT COMPARED: first status " << int(first) << "/0, rows "
                  << book.history_end() << "/1\n";
        return false;
    }
    const auto saved = encode(book.history_at(0));
    const auto second = put(2, space.size());
    if (second != Status::programming_error || book.history_end() != 1
        || book.last_ordinal() != 1 || store.transaction_active() || store.record_count() != 1
        || saved != encode(book.history_at(0))) {
        std::cerr << "FAIL: second acceptance status " << int(second) << '/'
                  << int(Status::programming_error) << " rows " << book.history_end() << "/1\n";
        return false;
    }
    return true;
}

bool ledger_limit() {
    TradeLedger rows;
    Trade trade{};
    trade.entry_id = "one";
    trade.entry_comment = "buy";
    trade.exit_id = "two";
    trade.exit_comment = "sell";
    trade.max_drawdown = 3.25;
    detail::TradeLedgerStorageProbe::one_row(rows, 13);
    rows.push_back(trade);
    try {
        rows.push_back(trade);
    } catch (const std::system_error& error) {
        const std::system_error expected{ENOSPC, std::generic_category(),
                                         "trade history capability exhausted"};
        History before, after;
        before.append(trade);
        if (rows.size() == 1) after.append(rows.read(0));
        if (error.code() == expected.code() && std::string(error.what()) == expected.what()
            && rows.size() == 1 && before.trades.value == after.trades.value) return true;
        std::cerr << "FAIL: ledger error " << error.what() << '/' << expected.what()
                  << ", rows " << rows.size() << "/1\n";
        return false;
    }
    std::cerr << "FAIL: second ledger append accepted\n";
    return false;
}

struct BadRow final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    bool check() {
        pyramid_entries_.push_back({100, start, 1, "held", 0, "opening"});
        pyramid_entries_.back().max_runup = std::numeric_limits<double>::infinity();
        position_side_ = PositionSide::LONG;
        position_qty_ = 1;
        NativeSettlementStage stage;
        stage.prepare(*this, 1, 1);
        stage.phase = NativeSettlementStage::Phase::Ready;
        stage.was_long = stage.closes = true;
        stage.closed = stage.fx = 1;
        stage.closing_indices.push_back(0);
        stage.closing_quantities.push_back(1);
        unsigned labels = 0;
        stage.label_entry = [&](std::size_t, std::string&) { ++labels; };
        const execution::PhysicalExecutionContext context{start + 60000, 1, std::nullopt, 1};
        // An invalid resulting quantity is refused before any row is
        // committed. Money on the row itself can carry an infinity.
        stage.after_qty = std::numeric_limits<double>::infinity();
        const auto refused = settle_source_staged_execution(stage, {102, "cut", ""}, {}, context);
        if (refused.status != execution::Status::InvalidAccounting || labels
            || closed_trade_count() || pyramid_entries_.size() != 1
            || pyramid_entries_[0].qty != 1 || position_qty_ != 1) {
            std::cerr << "FAIL: nonfinite quantity status " << int(refused.status) << '/'
                      << int(execution::Status::InvalidAccounting) << " labels " << labels
                      << "/0 trades " << closed_trade_count() << "/0\n";
            return false;
        }
        stage.after_qty = 0;
        const auto result = settle_source_staged_execution(stage, {102, "cut", ""}, {}, context);
        if (result.status == execution::Status::Applied && labels == 1
            && closed_trade_count() == 1 && pyramid_entries_.empty() && position_qty_ == 0
            && closed_trade(0).max_runup == std::numeric_limits<double>::infinity()) return true;
        std::cerr << "FAIL: nonfinite row status " << int(result.status) << '/'
                  << int(execution::Status::Applied) << " labels " << labels
                  << "/1 trades " << closed_trade_count() << "/1\n";
        return false;
    }
};

struct Rounding final : source::PineStrategyHost {
    static constexpr std::array<int, 4> modes{FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO, FE_TONEAREST};
    static constexpr double fee = 0.12345678915;
    static constexpr double quantity = 1.234567891;
    struct Amounts { double units, ticket; };
    std::vector<Amounts> seen;

    Rounding() {
        source::PineStrategyConfig config;
        config.pyramiding = 4;
        config.process_orders_on_close = true;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1e-8);
    }
    static void mode(int value) {
        if (std::fesetround(value) || std::fegetround() != value)
            throw std::runtime_error("NOT COMPARED: rounding mode unavailable");
    }
    void on_source_bar(const Bar&) override {
        const auto i = static_cast<std::size_t>(pine_bar_index());
        if (i >= modes.size()) return;
        mode(modes[i]);
        strategy_entry(std::to_string(i), true, absent, absent, quantity);
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        seen.push_back({event.filled_working, event.current_ticket});
    }
};

bool rounding() {
    struct Restore {
        int original = std::fegetround();
        ~Restore() { std::fesetround(original); }
    } restore;
    Rounding host;
    if (!run(host, prices(5))) return false;
    if (host.seen.size() != host.modes.size()) {
        std::cerr << "NOT COMPARED: fills " << host.seen.size() << '/' << host.modes.size() << '\n';
        return false;
    }
    for (std::size_t i = 0; i < host.seen.size(); ++i) {
        host.mode(host.modes[i]);
        const auto size = order_machine::whole_step_size(host.quantity, 1e-8);
        const double cost = order_action::rounded_money(size.units * host.fee);
        if (std::memcmp(&size.units, &host.seen[i].units, sizeof(double))
            || std::memcmp(&cost, &host.seen[i].ticket, sizeof(double))) {
            std::cerr << "FAIL: mode " << host.modes[i] << std::hexfloat << " size "
                      << host.seen[i].units << '/' << size.units << " ticket "
                      << host.seen[i].ticket << '/' << cost << '\n';
            return false;
        }
    }
    return true;
}

struct LongRun final : Turns {
    LongRun() : Turns(true) { spill(*this); }
    using Sample = std::array<std::size_t, 6>;
    std::vector<Sample> samples;

    void on_source_bar(const Bar& bar) override {
        Turns::on_source_bar(bar);
        const auto trades = closed_trade_count();
        if (!(pine_bar_index() % 2) || (trades != 200 && trades != 20000)) return;
        const auto& link = source::OrderLinkTest::active(link_);
        const std::array pools{link.note_pool, link.order_pool, link.settlement_pool};
        std::size_t bytes = link.borrowed.resident_bytes()
            + link.entry_lots.capacity() * sizeof(link.entry_lots[0]), spills = 0;
        for (const auto& pool : pools) {
            const auto usage = pool->usage();
            bytes += usage.resident_bytes;
            spills += usage.spilled;
        }
        const auto machine = link.machine.order_cache_usage();
        const auto& core = NativeExecutionConsumer::bound(*this).request_core();
        const auto peak = core.native_window_stats().journal;
        const auto sizes = detail::TradeLedgerStorageProbe::extents(trades_);
        if (spills != pools.size() || !peak.rows || !peak.width || core.history_end() <= peak.rows
            || core.history_base() || !sizes[0] || !sizes[1]) {
            std::cerr << "NOT COMPARED: pools spilled " << spills << '/' << pools.size() << " journal base "
                      << core.history_base() << "/0 rows " << core.history_end() << " must exceed "
                      << peak.rows << " ledger extents " << sizes[0] << ',' << sizes[1]
                      << "/both positive\n";
            throw std::runtime_error("missing spill");
        }
        samples.push_back({bytes, machine.orders.resident_bytes + machine.names.resident_bytes,
            machine.match.resident_bytes + machine.output.resident_bytes,
            link.machine.owned_cache_usage().resident_bytes(), peak.rows * peak.width,
            trades_.cache_resident_bytes() + trades_.resident_size() * TradeLedger::kRecordBytes});
        std::cout << "trades " << trades << " resident bytes";
        for (auto value : samples.back()) std::cout << ' ' << value;
        std::cout << '\n';
    }
};

bool memory() {
    LongRun host;
    if (!run(host, prices(40002))) return false;
    if (host.samples.size() != 2) {
        std::cerr << "NOT COMPARED: resident samples " << host.samples.size() << "/2\n";
        return false;
    }
    if (host.samples.front() == host.samples.back()) return true;
    std::cerr << "FAIL: resident bytes changed between trades 200 and 20000\n";
    return false;
}
} // namespace

int main(int argc, char** argv) try {
    const std::string_view row = argc == 2 ? argv[1] : "";
    if (argc == 1 || row == "counts") {
        if (!count_work(static_cast<order_action::TradeWork*>(nullptr))) return 1;
        if (argc == 2) return 0;
    }
    if (argc > 2 || (argc == 2 && row != "compare")) {
        std::cerr << "expected counts or compare\n";
        return 1;
    }
    return fine_limit() && read_turns() && corrected_terms() && mixed_runs() && exhausted(false) && exhausted(true)
        && publication() && refused_append() && placement_limit() && ledger_limit() && BadRow{}.check()
        && rounding() && memory() ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
}
