#include "../src/native_execution_consumer.hpp"
#include "../src/engine_settlement_stage.hpp"
#include "command_scratch_cache_run_fixture.hpp"
#include <pineforge/native_toolkit.hpp>
#include <orders/call.hpp>
#if __has_include("../src/native_query_snapshot.hpp")
#include "../src/native_query_snapshot.hpp"
#endif

#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace pineforge {
namespace native_toolkit {
inline namespace native_toolkit_v1 {
struct HostKey {
    std::string value;
    bool operator<(const HostKey& other) const { return value < other.value; }
};
template<class Key> struct OrderKeyCodec;
template<> struct OrderKeyCodec<HostKey> {
    static constexpr bool enabled = true;
    static const std::string& encode(const HostKey& key) { return key.value; }
};
}
}
inline namespace engine_script_run_v22 {
struct NativeExecutionConsumerProbe {
    static NativeBarViews staged(const NativeExecutionConsumer& consumer) {
        return consumer.pending_bar_views_.context();
    }
    template<class Rows>
    static auto bytes(const Rows& rows, int) -> decltype(rows.resident_bytes()) {
        return rows.resident_bytes();
    }
    template<class T>
    static std::size_t bytes(const std::vector<T>& rows, long) {
        return rows.capacity() * sizeof(T);
    }
    static std::size_t feed_bytes(const NativeExecutionConsumer& consumer) {
        const auto& pending = consumer.pending_bar_views_;
        return bytes(pending.descriptors, 0) + bytes(pending.slots, 0);
    }
};
}
}

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Host : NativeStrategyHost {
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

template<class W>
auto feed_budget(W& w, std::size_t n, int) -> decltype(w.feed_cache_bytes = n, void()) {
    w.feed_cache_bytes = n;
}
template<class W> void feed_budget(W&, std::size_t, long) {}

void feed_table() {
    Host small, large;
    Bar bar{};
    std::int64_t close = 1;
    std::array<const NativeInstrumentFeedView*, 4097> slots{};
    const auto stage = [&](Host& host, std::size_t budget) {
        CacheDefaults::NativeWindows w;
        feed_budget(w, budget, 0);
        CacheDefaults{}.apply_native(host, w);
        NativeInstrumentFeedView present{{&bar, 1}, &close}, empty{};
        for (std::size_t i = 0; i < slots.size(); ++i)
            slots[i] = i % 3 == 0 ? nullptr : i % 3 == 1 ? &empty : &present;
        host.consumer().stage_instrument_feed_views(slots.data(), slots.size());
        slots.fill(nullptr);
        return NativeExecutionConsumerProbe::staged(host.consumer());
    };
    constexpr std::size_t budget = 64;
    const auto a = stage(small, budget), b = stage(large, 1024 * 1024);
    // xnat-345/346: a slot and its descriptor share one allowance, even for empty feeds.
    require(NativeExecutionConsumerProbe::feed_bytes(small.consumer()) <= budget, "feed table grew");
    // D1: the host's table can die, including null and present-empty slots.
    require(a.instrument_feed_count == slots.size() && b.instrument_feed_count == slots.size(),
            "feed count");
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto* x = a.instrument_feeds[i];
        const auto* y = b.instrument_feeds[i];
        // xnat-345/346: the copied descriptors keep exactly the host's spans.
        require((x == nullptr) == (y == nullptr) && (!x || (x->bars.data == y->bars.data
            && x->bars.size == y->bars.size && x->close_ms == y->close_ms)), "feed slot");
    }
}

void query_snapshots() {
    constexpr std::size_t count = 1000, budget = 32;
    const std::string name(500, 'x');
#if __has_include("../src/native_query_snapshot.hpp")
    using Snapshot = detail::NativeQuerySnapshot<pf_native_working_v1>;
    const auto capture = [&](std::size_t bytes) {
        Snapshot snapshot;
        snapshot.capture(bytes, [&](auto emit) {
            for (std::size_t i = 0; i < count; ++i) {
                pf_native_working_v1 row{};
                row.incarnation = i;
                const auto comment = std::to_string(i);
                emit(row, name, comment);
            }
        }, &pf_native_working_v1::label, &pf_native_working_v1::comment);
        return snapshot;
    };
    const auto a = capture(budget), b = capture(4 * 1024 * 1024);
    // xnat-383/387: the combined row and string allowance also covers empty caches.
    require(a.resident_bytes() <= budget && a.size() == count && a.size() == b.size(),
            "query snapshot charge");
    const char* first = a[0].label;
    for (auto i = count; i-- > 0;) {
        // D4: indexed reads preserve all projected fields and pointer lifetimes.
        require(a[i].incarnation == b[i].incarnation && !std::strcmp(a[i].label, b[i].label)
                && !std::strcmp(a[i].comment, b[i].comment) && first == name, "snapshot copy");
    }
#else
    std::vector<NativeOpenLot> lots(count);
    for (auto& lot : lots) lot.entry_label = name;
    // xnat-387: the base C cache keeps an owning row per lot.
    require(lots.capacity() * sizeof(NativeOpenLot) <= budget, "query snapshot charge");
#endif
}

template<class View, class Visit>
auto walk(View v, Visit visit, int) -> decltype(v.visit(visit)) {
    return v.visit(visit);
}
template<class View, class Visit>
bool walk(View v, Visit visit, long) {
    const std::vector<typename View::value_type> copy = v;
    for (const auto& row : copy) if (!visit(row)) return false;
    return true;
}

void book_walks() {
    no::WorkingRequestCore core{{"views", 1}};
    std::uint64_t inc = 1, ord = 1;
    for (int i = 0; i < 4100; ++i) {
        no::Request r{no::Transact{1}, std::to_string(i), "resting"};
        r.trigger = no::Limit{10};
        // xnat-415: a live handle for each request, including the spill suffix.
        require(core.submit(r, 0, inc, ord).handle.has_value(), "request refused");
    }
    const std::vector<no::LiveRequest> live = core.live();
    const std::vector<no::CommandEvent> history = core.history();
    std::size_t i = 0;
    std::size_t extra = 0;
    const auto book = walk(core.live(), [&](const auto& row) {
        if (i < 32 && &row != &core.live().at(i)) ++extra;
        // D4: priority order equals the complete owning export.
        require(row.handle() == live.at(i++).handle(), "book order");
        return true;
    }, 0);
    // xnat-415: streaming walks have only one active row.
    require(i == live.size() && book && extra == 0, "live export copied resident rows");
    i = 0;
    const auto journal = walk(core.history(), [&](const auto& event) {
        if (&event != &core.history().at(i)) ++extra;
        const auto ordinal = [](const auto& row) { return row.ordinal; };
        // D4: command kind and ordinal match the owning conversion.
        require(event.index() == history.at(i).index()
            && std::visit(ordinal, event) == std::visit(ordinal, history.at(i)), "history order");
        return ++i != 257;
    }, 0);
    // xnat-411: a cancelled walk stops at its caller's chosen row.
    require(i == 257 && !journal && extra == 0, "journal export copied rows");
}

template<class Key, class Write>
auto write_key(const Key& key, std::size_t bytes, Write write, int)
    -> decltype(key.visit_encoding(bytes, write), void()) {
    key.visit_encoding(bytes, write);
}
template<class Key, class Write>
void write_key(const Key& key, std::size_t, Write write, long) {
    std::string output;
    append(output, key);
    write(output.data(), output.size());
}
void key_chunks() {
    const no::SessionKey key(std::string(65537, '\0') + "suffix");
    std::string expected, actual;
    append(expected, key);
    constexpr std::size_t bytes = 3;
    write_key(key, bytes, [&](const char* p, std::size_t size) {
        // xnat-630: even the length word can span chunks.
        require(size <= bytes, "key chunk");
        actual.append(p, size);
    }, 0);
    // D6: the host receives the original binary representation, including NULs.
    require(expected == actual, "key encoding");
}

void profit_rows() {
    constexpr std::size_t count = 4097, budget = 16;
#if __has_include("../src/native_query_snapshot.hpp")
    NativePrecommitView view;
    NativeCurrentExecutionPreview query;
    detail::ScratchArray<double> a;
    detail::PreviewProfits small(view.closed_row_pnl, &a, budget);
    detail::PreviewProfits large(query.closed_row_pnl);
    small.prepare(count);
    large.prepare(count);
    for (std::size_t i = 0; i < count; ++i) {
        small.push_back(static_cast<double>(i) * -0.125);
        large.push_back(static_cast<double>(i) * -0.125);
    }
    a.discard_pages();
    // xnat-650/651: both precommit and inspection use a bounded, contiguous profit span.
    require(view.closed_row_pnl.capacity() == 0 && a.resident_bytes() <= budget
            && !std::memcmp(a.data(), query.closed_row_pnl.data(), count * sizeof(double)),
            "profit span");
#else
    NativePrecommitView view;
    view.closed_row_pnl.resize(count);
    // xnat-650: the original reusable profit vector retains all rows.
    require(view.closed_row_pnl.capacity() * sizeof(double) <= budget, "profit span");
#endif
}

template<class H>
auto share(H& host, std::shared_ptr<NativeRunSpec> spec, int)
    -> decltype(host.configure_native_shared(spec)) {
    return host.configure_native_shared(spec);
}
template<class H>
NativeSetupResult share(H& host, std::shared_ptr<NativeRunSpec> spec, long) {
    return host.configure_native(*spec);
}
std::shared_ptr<NativeRunSpec> make_spec() {
    auto spec = std::make_shared<NativeRunSpec>();
    spec->identity = {"memory", 1};
    spec->input_tf = spec->script_tf = "1";
    spec->timezone = "UTC";
    spec->session = "24x7";
    spec->tickerid = "sample";
    spec->initial_capital = 10000;
    spec->point_value = spec->account_fx = 1;
    spec->event_retention = NativeEventRetention::Full;
    return spec;
}
void shared_spec() {
    Host a, b;
    auto spec = make_spec();
    NativeTimeframeSubscription sub;
    sub.tf = "2";
    sub.lookahead = true;
    spec->subscriptions.assign(2048, sub);
    const auto* storage = spec->subscriptions.data();
    // D3: both forms go through the same normalization.
    require(b.configure_native(*spec).status == NativeSetupStatus::Applied
        && share(a, spec, 0).status == NativeSetupStatus::Applied, "shared setup");
    spec.reset();
    // xnat-348: one backing, including all declarations, even after the host drops its owner.
    require(a.native_state().spec->subscriptions.data() == storage
        && native_run_spec_digest(*a.native_state().spec) == native_run_spec_digest(*b.native_state().spec),
        "shared specification copied or changed");
}

struct EventHost : Host {
    int bar = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar++ != 0) return;
        for (int i = 0; i < 64; ++i) {
            // xnat-353: commands, drivers and paired execution/account ordinals.
            require(submit(no::Request{no::Transact{(i % 2) ? -1.0 : 1.0}, "event", ""})
                .handle.has_value(), "event submission");
        }
    }
};
using EventVisitor = bool (*)(void*, const NativeMarketEvent&);
template<class H>
auto event_walk(H& host, void* context, EventVisitor visitor, int)
    -> decltype(host.native_visit_events(0, context, visitor), std::size_t{}) {
    host.native_visit_events(0, context, visitor);
    return host.consumer().request_core().native_window_stats().event_export.rows;
}
template<class H>
std::size_t event_walk(H& host, void* context, EventVisitor visitor, long) {
    const auto all = host.native_events(0);
    for (const auto& event : all) if (!visitor(context, event)) break;
    return all.size();
}
void event_suffix() {
    EventHost host;
    CacheDefaults::NativeWindows w;
    w.event_cache_bytes = 32;
    CacheDefaults{}.apply_native(host, w);
    // xnat-353: a full retained journal is the owning reference for the merge.
    require(host.configure_native(*make_spec()).status == NativeSetupStatus::Applied, "event setup");
    const std::array<Bar, 2> bars{{{100,100,100,100,1,1736121600000LL},
                                   {101,101,101,101,1,1736121660000LL}}};
    host.run(bars.data(), static_cast<int>(bars.size()));
    const auto all = host.native_events(0);
    struct Cursor { const std::vector<NativeMarketEvent>& all; std::size_t i; } cursor{all, 0};
    const auto retained = event_walk(host, &cursor, [](void* p, const NativeMarketEvent& row) {
        auto& c = *static_cast<Cursor*>(p);
        const auto& ref = c.all.at(c.i++);
        // D4: equal ordinals must retain their original event kind order.
        require(ref.kind == row.kind && ref.ordinal == row.ordinal, "event merge");
        return true;
    }, 0);
    // xnat-353: only the current event is exported at any one time.
    require(retained == 1 && cursor.i == all.size() && all.size() > 64, "event suffix retained");
}

template<class Owner>
auto bind_ids(const no::RunIdentity& run, const std::vector<std::uint64_t>& ids, int)
    -> decltype(Owner::from_incarnations(run, ids.data(), ids.size(), 1)) {
    return Owner::from_incarnations(run, ids.data(), ids.size(), 1);
}
template<class Owner>
Owner bind_ids(const no::RunIdentity& run, const std::vector<std::uint64_t>& ids, long) {
    Owner owner;
    owner.cycle = 1;
    for (auto id : ids) owner.openings.push_back({run, id});
    return owner;
}
void opening_ranges() {
    const no::RunIdentity run{"openings", 1};
    std::vector<std::uint64_t> ids;
    for (std::uint64_t i = 5000; i; --i) ids.push_back(i);
    const auto owner = bind_ids<no::BindOpenings>(run, ids, 0);
    // xnat-441: the original order must be readable even if the request is refused.
    require(owner.openings.capacity() == 0 && owner.external_openings
        && owner.external_openings->count() == ids.size(), "owning binding");
    no::RequestHandle row;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        // D6: no membership loss or sorting before validation.
        require(owner.external_openings->opening_at(i, row) == detail::ScratchStatus::ok
            && row == no::RequestHandle{run, ids[i]}, "submitted origin");
    }
    std::shared_ptr<const no::OpeningReadback> frozen;
    // xnat-442: the authority can share the frozen owner in canonical order.
    require(no::freeze_openings(run, *owner.external_openings, frozen) == detail::ScratchStatus::ok
        && frozen->count() == ids.size() && frozen->opening_at(0, row) == detail::ScratchStatus::ok
        && row.incarnation == ids.back(), "frozen origins");
}

template<class Book>
auto resident(const Book& book, int) -> decltype(book.storage_usage().resident_bytes) {
    return book.storage_usage().resident_bytes;
}
template<class Book>
std::size_t resident(const Book& book, long) { return book.size() * sizeof(no::RequestHandle); }
struct KeyHost : Host {
    native_toolkit::OrderBook<native_toolkit::HostKey> book{*this};
    bool sent = false;
    static native_toolkit::HostKey key(int i) {
        return {std::string(513, 'k') + '\0' + std::to_string(i)};
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (!sent) {
            sent = true;
            for (int i = 0; i < 512; ++i) {
                // xnat-631: each distinct binary key gets the handle the host issued.
                require(book.submit_or_replace(key(i), no::Request{no::Transact{1}, "open", ""})
                        .has_value(), "key rejected");
            }
        } else {
            // D7: terminal keys are known until cancelled or explicitly forgotten.
            require(book.cancel_outcome(key(17)).known && !book.contains(key(17)), "lost terminal key");
            book.forget(key(18));
        }
    }
};
template<class Session>
auto session(const native_toolkit::HostKey& key, int) -> decltype(Session::from_host(key)) {
    return Session::from_host(key);
}
template<class Session>
Session session(const native_toolkit::HostKey& key, long) { return Session(key.value); }
void host_sessions() {
    std::array<native_toolkit::HostKey, 1024> keys;
    no::StoredOpeningRange spilled;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        keys[i] = KeyHost::key(static_cast<int>(i));
        spilled.append({{session<no::SessionKey>(keys[i], 0), 1}, i + 1});
    }
    for (std::size_t i = 0; i < keys.size(); ++i) {
        no::RequestHandle row;
        // D7: every serialized key borrows its host's storage, even across scratch reads.
        require(spilled.opening_at(i, row) == detail::ScratchStatus::ok
            && &row.run.session_key.string() == &keys[i].value, "session interned");
        // D6: the normal interned form and the borrowed form name the same session.
        require(row.run.session_key == no::SessionKey(keys[i].value), "session equality");
    }
}
void toolkit_keys() {
    KeyHost a, b;
    const auto run = [](KeyHost& host, std::size_t bytes) {
        CacheDefaults policy;
        policy.order_cache_bytes = bytes;
        host.set_cache_policy(policy);
        // xnat-631: cache placement must not affect order admission.
        require(host.configure_native(*make_spec()).status == NativeSetupStatus::Applied, "key setup");
        const std::array<Bar, 2> bars{{{100,100,100,100,1,1736121600000LL},
                                       {101,101,101,101,1,1736121660000LL}}};
        host.run(bars.data(), static_cast<int>(bars.size()));
    };
    constexpr std::size_t bytes = 32;
    run(a, bytes);
    run(b, 1024 * 1024);
    // xnat-631: the index and text share the order allowance; only two keys left the book.
    require(resident(a.book, 0) <= bytes && a.book.size() == 510, "unbounded key index");
    for (int i = 0; i < 512; ++i) {
        // D7: no implicit expiry and no aliasing after a NUL.
        require(a.book.handle(KeyHost::key(i)) == b.book.handle(KeyHost::key(i)), "key mapping");
    }
}

struct TextHost : Host {
    void populate(std::size_t bytes) {
        trades_.set_materialized_cache_bytes(bytes);
        for (int i = 0; i != 250; ++i) {
            Trade trade{};
            trade.entry_id = "id" + std::to_string(i);
            trade.entry_comment.assign(70000 + i, static_cast<char>('a' + i % 26));
            trades_.push_back(trade);
        }
    }
    std::size_t resident() const { return trades_.resident_size(); }
};
void retained_text() {
    TextHost tiny, large;
    tiny.populate(0);
    large.populate(1024 * 1024);
    const auto before = tiny.resident();
    const auto id = TradeLedger::ReportText::EntryId;
    const auto comment = TradeLedger::ReportText::EntryComment;
    const char* first = TradeLedger::report_text(tiny, 0, id);
    const char* wide = TradeLedger::report_text(tiny, 0, comment);
    for (int i = 1; i != 250; ++i) {
        // D2: asking for the same field again must not overwrite the first ID.
        require(!std::strcmp(TradeLedger::report_text(tiny, i, id), TradeLedger::report_text(large, i, id))
            && !std::strcmp(first, "id0"), "borrowed id overwritten");
        // xord-71: the requested comment crosses the transfer window.
        require(!std::strcmp(TradeLedger::report_text(tiny, i, comment),
                             TradeLedger::report_text(large, i, comment)), "wide comment");
    }
    // xord-70/71: neither row eviction nor later reads retire published pointers.
    require(before == tiny.resident() && std::string_view(wide) == std::string(70000, 'a'),
            "published text expired");
}

template<class Usage>
auto stage_bytes(const Usage& usage, int) -> decltype(usage.stage_bytes) {
    return usage.stage_bytes;
}
template<class Usage>
std::size_t stage_bytes(const Usage& usage, long) {
    return usage.closes * (sizeof(double) + sizeof(std::size_t));
}

struct CutHost : Host {
    int bar = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar == 0) {
            for (int i = 0; i < 96; ++i) {
                // xord-60: long labels stay attached to their original lots.
                require(submit(no::Request{no::Transact{2}, std::string(500, 'z') + std::to_string(i),
                                            "lot"}).handle.has_value(), "open");
            }
        } else if (bar == 1) {
            // xord-61/62: close 64 lots and half of the next in one ticket.
            require(submit(no::Request{no::Transact{-129}, "cut", ""}).handle.has_value(), "cut");
        }
        ++bar;
    }
};
void staged_cuts() {
    CutHost a, b;
    const auto run = [](CutHost& host, std::size_t bytes) {
        CacheDefaults policy;
        policy.lot_cache_bytes = bytes;
        host.set_cache_policy(policy);
        auto spec = make_spec();
        spec->initial_capital = 1000000;
        spec->fee_kind = NativeFeeKind::CashPerExecution;
        spec->fee_value = 0.5;
        // xord-60/61/62: use a nonzero fee to exercise commission allocation.
        require(host.configure_native(*spec).status == NativeSetupStatus::Applied, "cut setup");
        const std::array<Bar, 3> bars{{{100,100,100,100,1,1736121600000LL},
                                       {101,101,101,101,1,1736121660000LL},
                                       {103,103,103,103,1,1736121720000LL}}};
        order_machine::storage::SettlementUsage usage;
        host.run(bars.data(), static_cast<int>(bars.size()));
        // xord-61/62: no comparison unless the intended multi-cut was staged.
        require(usage.closes == 65 && host.trade_count() == 65, "multi-cut missing");
        // Memory rule: all three staged arrays share one lot allowance.
        require(stage_bytes(usage, 0) <= bytes, "cut stage grew");
    };
    run(a, 32);
    run(b, 1024 * 1024);
    const auto x = a.native_open_lots(103), y = b.native_open_lots(103);
    // xord-60: the partial survivor and the untouched suffix keep their original order.
    require(x.size() == 32 && x.size() == y.size() && x.front().signed_units == 1, "survivors");
    for (std::size_t i = 0; i < x.size(); ++i) {
        // D6: preserve identity, quantity, fee and sampled excursions.
        require(x[i].entry_label == y[i].entry_label && x[i].entry_incarnation == y[i].entry_incarnation
            && x[i].signed_units == y[i].signed_units && x[i].entry_commission == y[i].entry_commission
            && x[i].favorable_excursion == y[i].favorable_excursion
            && x[i].adverse_excursion == y[i].adverse_excursion, "survivor changed");
    }
    for (int i = 0; i < a.trade_count(); ++i) {
        const auto left = a.get_trade(i), right = b.get_trade(i);
        // xord-61/62: compare corresponding cuts and their commission shares.
        require(left.qty == right.qty && left.entry_id == right.entry_id && left.pnl == right.pnl
            && left.commission == right.commission && left.cumulative_pnl == right.cumulative_pnl, "trade changed");
    }
}

struct TextRead {
    std::string value;
    std::size_t peak = 0;
    void add(std::string_view text) {
        value.append(text);
        peak = std::max(peak, text.size());
    }
};
template<class Core>
auto payload(Core& core, TextRead& text, std::size_t bytes, int)
    -> decltype(core.visit_journal_payload(0, bytes, nullptr, nullptr), void()) {
    const auto status = core.visit_journal_payload(0, bytes, &text,
        [](void* p, const auto& part) {
            if (part.kind == decltype(part.kind)::Text) static_cast<TextRead*>(p)->add(part.bytes);
            return true;
        });
    // xnat-404/405: the sealed page was read to its end.
    require(status == detail::ScratchStatus::ok, "journal payload read");
}
template<class Core>
void payload(Core& core, TextRead& text, std::size_t, long) {
    const auto& request = std::get<no::AcceptedEvent>(core.history().front()).definition->request;
    text.add(request.label);
    text.add(request.comment);
}
void spanning_payload() {
    no::WorkingRequestCore core{{"payload", 1}};
    std::uint64_t inc = 1, ord = 1;
    const std::string name(90000, 'w');
    for (int i = 0; i != 2100; ++i) {
        // xnat-405: first event exceeds an archive page, then leaves the journal tail.
        require(core.submit(no::Request{no::Transact{1}, i ? "x" : name, "end"}, 0, inc, ord)
            .handle.has_value(), "payload setup");
    }
    TextRead a, b;
    payload(core, a, 17, 0);
    payload(core, b, 65536, 0);
    // D1: each field can cross many callbacks without changing any byte.
    require(a.peak <= 17 && a.value == b.value && a.value == name + "end", "payload bound");
}

struct MemberRead {
    std::size_t peak = 0;
    std::uint64_t n = 0;
    std::string session;
    void take(const no::RequestHandle& member) {
        // xnat-406/410: rejected ownership preserves bad input in encounter order.
        require(member.incarnation == ++n && member.run.session_key == "foreign", "member order");
    }
};
template<class Core>
auto members(Core& core, MemberRead& cursor, int)
    -> decltype(core.visit_journal_payload(0, 3, nullptr, nullptr), void()) {
    const auto status = core.visit_journal_payload(0, 3, &cursor, [](void* p, const auto& part) {
        auto& out = *static_cast<MemberRead*>(p);
        using Kind = decltype(part.kind);
        out.peak = std::max(out.peak, part.bytes.size());
        if (part.kind == Kind::Session) out.session.append(part.bytes);
        if (part.kind == Kind::Opening && part.count) {
            out.take({{out.session, part.run_number}, part.value});
            out.session.clear();
        }
        return true;
    });
    // D1: each visit consumes one full record without an owning vector.
    require(status == detail::ScratchStatus::ok, "payload visitor");
}
template<class Core>
void members(Core& core, MemberRead& cursor, long) {
    const auto& request = std::get<no::RejectedEvent>(core.history().front()).request;
    const auto& list = std::get<no::BindOpenings>(request.owner).openings;
    cursor.peak = list.size() * sizeof(no::RequestHandle);
    for (const auto& member : list) cursor.take(member);
}
void journal_members() {
    constexpr auto page = command_cache_test::page_bytes;
    std::vector<std::byte> space(512 * page);
    detail::FixedMemoryScratchBacking backing{{space.data(), space.size()}, page};
    detail::CommandScratchStore store{command_cache_test::config(), &backing};
    no::WorkingRequestCore codec{{"codec", 1}}, archive{{"archive", 1}};
    no::bind_journal_codec(codec, store);
    no::BindOpenings owner;
    owner.cycle = 1;
    for (std::uint64_t i = 1; i <= 1700; ++i) owner.openings.push_back({{"foreign", 7}, i});
    no::Request request{no::Transact{0}, "refused", ""};
    request.owner = owner;
    std::uint64_t inc = 1, ord = 1;
    archive.submit(request, 0, inc, ord);
    const auto source = no::encode_journal_record(archive.history().front());
    // xnat-404/410: import exactly the archive's refused event into a page-backed codec.
    require(no::append_journal_record(codec, source) == detail::ScratchStatus::ok, "codec import");
    for (int i = 0; i != 2100; ++i)
        archive.submit(no::Request{no::Transact{0}, "padding", ""}, 0, inc, ord);
    MemberRead a, b;
    members(codec, a, 0);
    members(archive, b, 0);
    // D1: no member array or key text is rebuilt in either decode buffer.
    require(a.peak <= 3 && b.peak <= 3 && a.n == owner.openings.size() && a.n == b.n,
            "member payload charge");
}

// Keep the cases runnable with the original desk and the round-2 counters.
template<class Desk>
auto desk_budget(Desk& desk, std::size_t bytes, int)
    -> decltype(desk.set_desk_cache_policy({bytes}), void()) {
    desk.set_desk_cache_policy({bytes});
}
template<class Desk> void desk_budget(Desk&, std::size_t, long) {}

template<class Desk>
auto owned(const Desk& desk, int) -> decltype(desk.owned_cache_usage().resident_bytes()) {
    return desk.owned_cache_usage().resident_bytes();
}
template<class Desk> std::size_t owned(const Desk&, long) { return 0; }

template<class Desk>
auto pressure_matches(const Desk& desk, std::size_t peak, int)
    -> decltype(desk.owned_cache_usage().spill_pressure_bytes(), bool()) {
    const auto usage = desk.owned_cache_usage();
    const auto live = usage.resident_bytes();
    // pressure tracks current excess; releasing an owner keeps the peak.
    return usage.peak_bytes == peak
        && usage.spill_pressure_bytes() == (live > usage.limit ? live - usage.limit : 0);
}
template<class Desk> bool pressure_matches(const Desk&, std::size_t, long) { return false; }

struct Note { std::array<char, 256> bytes{}; };
using Desk = pine::orders::Desk;
std::size_t rank_key(const std::string&, std::size_t, std::size_t) { return 0; }

void receipt_lifetime() {
    Desk small({1, 1}, rank_key), large({1, 1}, rank_key);
    constexpr std::size_t limit = 1024;
    desk_budget(small, limit, 0);
    desk_budget(large, 1024 * 1024, 0);
    for (auto* desk : {&small, &large}) desk->start();
    for (int i = 0; i < 64; ++i) {
        for (auto* desk : {&small, &large}) {
            desk->order({"live", "live"}, order_machine::Side::Buy, 1);
            const auto ticket = desk->orders().back().place;
            auto* note = desk->mutable_receipt<Note>(ticket);
            const auto charged = owned(*desk, 0);
            // xord-40: the receipt belongs to the live ticket, not each borrow.
            require(note && note == desk->mutable_receipt<Note>(ticket)
                    && owned(*desk, 0) == charged, "duplicate receipt");
            note->bytes[0] = 'r';
            desk->order({"other", "other"}, order_machine::Side::Buy, 1);
            using Wide = std::array<char, 2048>;
            auto* wide = desk->mutable_receipt<Wide>(desk->orders().back().place);
            const auto peak = owned(*desk, 0);
            // expectation corrected: refused -> admitted and counted above the threshold.
            require(wide && desk->receipt<Wide>(desk->orders().back()) == wide
                && charged >= sizeof(Note) && peak >= charged + sizeof(Wide)
                && (desk != &small || (charged <= limit && peak > limit))
                && pressure_matches(*desk, peak, 0), "wide receipt accounting");
            desk->cancel("other");
            // release the excess while preserving the first receipt and peak.
            require(owned(*desk, 0) == charged && pressure_matches(*desk, peak, 0)
                    && desk->receipt<Note>(desk->orders().front()) == note
                    && note->bytes[0] == 'r', "receipt retired early");
            desk->cancel("live");
            // xord-40: the last drop returns the entire charge, even after many cycles.
            require(owned(*desk, 0) == 0, "receipt charge leaked");
        }
        // D6: budget placement must not change the machine's ticket sequence.
        require(small.state().tail == large.state().tail, "ticket sequence changed");
    }
}

void snapshot_lifetime() {
    Desk desk({1, 1}, rank_key);
    constexpr std::size_t limit = 65536;
    desk_budget(desk, limit, 0);
    desk.start();
    const std::string key(1200, 's');
    desk.order({key, key}, order_machine::Side::Buy, 1);
    const auto ticket = desk.orders().back().place;
    auto* receipt = desk.mutable_receipt<Note>(ticket);
    receipt->bytes[0] = 'a';
    const auto live = owned(desk, 0);
    {
        auto saved = desk.snapshot();
        const auto one = owned(desk, 0);
        // xord-53: copied order text and the independent receipt count beside the live one.
        require(one >= live * 2 + key.size() * 2 && one <= limit, "snapshot was not charged");
        std::vector<Desk::Snapshot> copies;
        for (int i = 0; i < 64; ++i) copies.push_back(saved);
        const auto peak = owned(desk, 0);
        // expectation corrected: refused -> every copy admitted and counted, moves free.
        require(copies.size() == 64 && peak == one + copies.size() * (one - live)
                && peak > limit && pressure_matches(desk, peak, 0), "snapshot accounting");
        copies.clear();
        // discarding copies clears pressure but retains the peak.
        require(owned(desk, 0) == one && pressure_matches(desk, peak, 0), "snapshot copies leaked");
        receipt->bytes[0] = 'b';
        desk.cancel(key);
        desk.restore(std::move(saved));
    }
    const auto* restored = desk.receipt<Note>(desk.orders().at(0));
    // D6: restore transfers the saved receipt without losing its ticket or charging it twice.
    require(restored && restored->bytes[0] == 'a' && desk.orders().front().place == ticket
            && owned(desk, 0) == live, "restored ownership");
    desk.jump(71);
    // xord-40: a fill releases the remaining live receipt.
    require(owned(desk, 0) == 0 && desk.held() == 1, "fill did not retire receipt");
}
}

int main() {
    const struct Case { const char* name; void (*run)(); } cases[] = {
        {"feed_table", feed_table}, {"query_snapshots", query_snapshots},
        {"spanning_payload", spanning_payload}, {"journal_members", journal_members},
        {"book_walks", book_walks}, {"key_chunks", key_chunks}, {"profit_rows", profit_rows},
        {"shared_spec", shared_spec}, {"event_suffix", event_suffix},
        {"opening_ranges", opening_ranges}, {"host_sessions", host_sessions}, {"toolkit_keys", toolkit_keys},
        {"retained_text", retained_text}, {"staged_cuts", staged_cuts},
        {"receipt_lifetime", receipt_lifetime}, {"snapshot_lifetime", snapshot_lifetime}
    };
    bool ok = true;
    for (const auto& test : cases) {
        try {
            test.run();
            std::cout << test.name << ": PASS\n";
        } catch (const std::exception& failure) {
            std::cerr << test.name << ": FAIL " << failure.what() << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
