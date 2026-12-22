#include "../src/native_execution_consumer.hpp"
#include "command_scratch_cache_run_fixture.hpp"
#include <pineforge/native_host.hpp>

#include <array>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

void borrowed_keys() {
    using Key = no::SessionKey;
    Key first("borrowed\0text", 13);
    Key other(first.data(), first.size());
    Key copy = first;
    const auto* borrowed = &first.string();
    first.clear();
    copy = "another";
    require(&other.string() == borrowed && other.size() == 13, "live key lost its identity");
    copy = other;
    std::string encoded, chunks;
    append(encoded, other);
    copy.visit_encoding(1, [&](const char* data, std::size_t n) {
        require(n == 1, "unexpected session transfer size");
        chunks.append(data, n);
    });
    require(&copy.string() == borrowed && encoded == chunks, "session encoding changed");
}

void receipt_window() {
    no::WorkingRequestCore core({"numbers", 1});
    std::uint64_t number = 1, ordinal = 1;
    no::Request request{no::Transact{1}, "waiting", ""};
    request.trigger = no::Limit{10};
    const auto handle = core.submit(request, 0, number, ordinal).handle.value();
    no::ReplaceOptions keep;
    keep.keep_handle = true;
    request.trigger = no::Limit{11};
    require(core.replace(handle, request, 0, number, ordinal, {}, keep).successor == handle,
            "reprice lost the original handle");
    const auto priority = core.find_live(handle)->priority();
    const auto next = core.submit(request, 0, number, ordinal).handle.value();
    require(next.incarnation == priority + 1, "the priority did not consume a number");
    const auto cohort = core.cohort_open();
    core.cohort_add(cohort, {handle.run, priority});
    require(core.cohort_receipts().back().status == no::CohortReceiptStatus::UnknownOrigin,
            "a priority was mistaken for a terminal request");
    core.cancel(handle, ordinal);
    core.cohort_add(cohort, handle);
    require(core.cohort_receipts().back().status == no::CohortReceiptStatus::TerminalOrigin,
            "an ended request was mistaken for an unknown origin");
    const auto& issued = core.issued_incarnations();
    require(issued.size() == 2 && issued.front().second == handle.incarnation
            && issued.back().first == next.incarnation, "priority became an issued handle");
    const auto limit = core.tail_window_config().receipt_rows;
    for (std::size_t i = 0; i < limit; ++i) core.cohort_add(cohort, next);
    require(core.retire_cohort_receipts(2) == 2 && core.cohort_receipts().size() == limit
            && core.cohort_receipts().front().origin == next, "lost the pending receipt suffix");
    const auto total = core.cohort_receipt_count();
    require(core.retire_cohort_receipts(total) == limit && core.cohort_receipt_base() == total
            && core.cohort_receipts().empty(), "receipt retirement lost its position");
    require(core.cohort_receipt_view().capacity() <= limit, "empty receipt window kept the entire burst");
    core.cohort_remove(cohort, next);
    require(core.cohort_receipt_count() == total + 1 && !core.cohort_contains(cohort, next),
            "receipt after retirement did not commit");
}

void oversized_visit() {
    constexpr auto page = command_cache_test::page_bytes;
    std::vector<std::byte> space(512 * page);
    detail::FixedMemoryScratchBacking backing{{space.data(), space.size()}, page};
    detail::CommandScratchStore store{command_cache_test::config(), &backing};
    no::WorkingRequestCore core({"visitor", 1}), source({"visitor", 1});
    no::bind_journal_codec(core, store);
    std::uint64_t number = 1, ordinal = 1;
    const no::Request request{no::Transact{1}, "visit", std::string(33000, 'v')};
    require(source.submit(request, 0, number, ordinal).handle.has_value(), "visitor submit refused");
    const auto record = no::encode_journal_record(source.history_at(0));
    require(no::append_journal_record(core, record) == detail::ScratchStatus::ok, "visitor import failed");
    // Push the original event beyond the resident journal as well.
    for (int i = 0; i < 2048; ++i)
        source.submit(no::Request{no::Transact{0}, "padding", ""}, 0, number, ordinal);
    for (const auto* journal : {&core, &source}) {
        std::weak_ptr<const no::RequestDefinition> borrowed;
        std::size_t seen = 0;
        const auto completed = journal->history().visit([&](const no::CommandEvent& event) {
            const auto& definition = std::get<no::AcceptedEvent>(event).definition;
            require(definition->request.comment == request.comment, "visitor truncated its row");
            ++seen;
            borrowed = definition;
            return false;
        });
        require(!completed && seen == 1, "journal ignored cancellation");
        require(borrowed.expired(), "journal visitor retained the large definition");
        const auto& first = std::get<no::AcceptedEvent>(journal->history_at(0));
        require(first.definition->request.comment == request.comment, "indexed read lost its payload");
    }
}

void roster_window() {
    no::WorkingRequestCore core({"members", 1});
    const auto cohort = core.cohort_open();
    const auto limit = CacheDefaults::NativeWindows{}.order_cache_bytes / sizeof(no::RequestHandle);
    std::uint64_t number = 1, ordinal = 1;
    const no::Request request{no::Transact{1}, "member", ""};
    std::vector<no::RequestHandle> members;
    for (std::size_t i = 0; i <= limit; ++i) {
        const auto handle = core.submit(request, 0, number, ordinal).handle.value();
        core.cohort_add(cohort, handle);
        core.cancel(handle, ordinal);
        members.push_back(handle);
    }
    while (members.size() > 1) {
        core.cohort_remove(cohort, members.back());
        members.pop_back();
    }
    const auto rosters = core.nonempty_cohorts();
    const auto& retained = rosters.at(cohort.value).origins;
    require(retained == members && core.cohort_contains(cohort, members.front()),
            "retirement removed a terminal member");
    require(retained.capacity() <= limit, "one member pinned the whole roster allocation");
}

bool book(const NativeExecutionConsumer& consumer, const NativeStrategyHost& host) {
    std::size_t lots = 0, requests = 0, live = 0;
    const auto a = host.visit_native_open_lots(101, &lots, [](void* p, const NativeOpenLotView& row) {
        require(row.entry_label == "opening" && row.signed_units == 1, "lot projection changed");
        ++*static_cast<std::size_t*>(p);
        return true;
    });
    const auto b = host.visit_native_working_requests(&requests, [](void* p, const NativeWorkingRequest& row) {
        require(row.definition->request.label == "closing", "working projection changed");
        ++*static_cast<std::size_t*>(p);
        return true;
    });
    consumer.request_core().live().visit([&](const auto&) { ++live; return true; });
    return a == detail::ScratchStatus::ok && b == detail::ScratchStatus::ok
        && lots == 1 && requests == 1 && live == 1;
}

struct Host final : NativeStrategyHost, NativePrecommitRows {
    static constexpr std::size_t repeats = 70;
    int bar = 0;
    no::CohortHandle cohort;
    no::CohortHandle other;
    no::RequestHandle opening;
    bool preview_rows = false;
    bool book_rows = false;
    mutable bool callback_rows = false;
    NativePrecommitVerdict validate_precommit_rows(const NativePrecommitView& view,
            const double* rows, std::size_t count) const override {
        if (view.inspected_closed_units > 0)
            callback_rows = view.closed_row_pnl.empty() && count == 1 && rows[0] == 1;
        return NativePrecommitVerdict::Admit;
    }
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto& core = consumer().request_core();
        if (++bar == 1) {
            cohort = cohort_open();
            no::Request order{no::Transact{1}, "opening", std::string(33000, 'a')};
            order.trigger = no::Limit{10};
            opening = submit(order).handle.value();
            cohort_add(cohort, opening);
            other = cohort_open();
            cohort_add(other, opening);
            cohort_add(cohort, opening);
            order.comment.clear();
            const auto cancelled = submit(order).handle.value();
            cohort_add(cohort, cancelled);
            require(cancel(cancelled).status == no::CancelStatus::Cancelled,
                    "resting request was not cancelled");
            for (std::size_t i = 0; i < repeats; ++i) {
                cohort_add(cohort, opening);
                require(cancel(cancelled).status == no::CancelStatus::NotWorking,
                        "cancelled handle became live");
            }
            order.trigger = no::Market{};
            const auto successor = replace(opening, order).successor.value();
            require(core.cohort_contains(cohort, successor), "live successor lost its root");
        } else if (bar == 2) {
            require(physical_position().signed_units == 1 && core.cohort_contains(cohort, opening)
                    && core.cohort_contains(other, opening),
                    "an open lot lost its root");
            const auto close = submit(no::Request{no::Transact{-1}, "closing", ""}).handle.value();
            book_rows = book(consumer(), *this);
            const auto preview = visit_current_execution_profits({close}, &preview_rows,
                [](void* p, const double* rows, std::size_t count) {
                    *static_cast<bool*>(p) = count == 1 && rows[0] == 0;
                });
            require(preview.closed_row_pnl.empty(), "preview copied the borrowed profits");
        } else {
            require(physical_position().signed_units == 0, "the lot did not close");
            require(core.cohort_contains(cohort, opening), "settlement erased command membership");
            cohort_add(cohort, opening);
        }
    }
};

struct EventCheck {
    const std::vector<NativeMarketEvent>& rows;
    std::size_t next = 0;
    bool operator()(const NativeMarketEvent& row) {
        const auto& expected = rows.at(next++);
        require(expected.ordinal == row.ordinal && expected.kind == row.kind,
                "event merge changed order");
        return true;
    }
};

bool events(Host& host, EventCheck& check) {
    const auto compare = [](void* p, const NativeMarketEvent& event) {
        return (*static_cast<EventCheck*>(p))(event);
    };
    require(host.native_visit_events(0, &check, compare), "incomplete event stream");
    std::size_t count = 0;
    require(!host.native_visit_events(0, &count, [](void* p, const NativeMarketEvent&) {
        ++*static_cast<std::size_t*>(p);
        return false;
    }), "event cancellation ignored");
    const auto cursor = check.rows.at(check.rows.size() / 3).ordinal;
    std::size_t suffix = 0;
    while (suffix < check.rows.size() && check.rows[suffix].ordinal <= cursor) ++suffix;
    require(suffix < check.rows.size(), "empty event suffix");
    EventCheck rest{check.rows, suffix};
    require(host.native_visit_events(cursor, &rest, compare), "incomplete event suffix");
    std::size_t seen = 0;
    const auto& core = host.consumer().request_core();
    const auto status = core.visit_journal_payload(0, 31, &seen, [](void* p, const no::JournalPayloadPart& field) {
        if (field.kind != no::JournalPayloadPart::Kind::Text || field.count != 33000) return true;
        auto& offset = *static_cast<std::size_t*>(p);
        require(field.offset == offset && !field.bytes.empty() && field.bytes.size() <= 31
                && field.bytes.find_first_not_of('a') == std::string_view::npos, "bad comment slice");
        offset += field.bytes.size();
        return offset < field.count;
    });
    return count == 1 && check.next == check.rows.size() && rest.next == check.rows.size()
        && seen == 33000 && status == detail::ScratchStatus::cancelled;
}

bool folded(const no::WorkingRequestCore& core, NativeEventRetention retention) {
    std::vector<std::uint64_t> members;
    for (const auto& roster : core.cohorts()) {
        members.push_back(roster.handle.value);
        members.push_back(roster.origins.size());
        for (const auto& root : roster.origins) members.push_back(root.incarnation);
    }
    require(members == std::vector<std::uint64_t>{1, 2, 1, 2, 2, 1, 1},
            "historical roster order or membership changed");
    const auto total = Host::repeats + 5;
    if (core.cohort_receipt_count() != total) return false;
    const auto receipts = core.cohort_receipt_view();
    if (retention == NativeEventRetention::Window)
        return receipts.empty() && core.cohort_receipt_base() == total;
    return core.cohort_receipt_base() == 0 && receipts.size() == total
        && receipts.front().status == no::CohortReceiptStatus::Applied
        && receipts.back().status == no::CohortReceiptStatus::TerminalOrigin;
}
}

int main() {
    std::string errors;
    receipt_window();
    oversized_visit();
    roster_window();
    borrowed_keys();
    for (auto retention : {NativeEventRetention::Full, NativeEventRetention::Window,
                           NativeEventRetention::Commands}) {
        Host host;
        CacheDefaults defaults;
        CacheDefaults::NativeWindows windows;
        windows.order_cache_bytes = retention == NativeEventRetention::Full ? 1 : 65536;
        windows.event_cache_bytes = 1;
        defaults.apply_native(host, windows);
        NativeRunSpec spec;
        spec.identity = {"live roots", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.tickerid = "sample";
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.event_retention = retention;
        require(host.configure_native(spec).status == NativeSetupStatus::Applied, "setup refused");
        const std::array<Bar, 3> bars{{
            {100, 100, 100, 100, 1, 1736121600000LL},
            {101, 102, 100, 101, 1, 1736121660000LL},
            {102, 102, 102, 102, 1, 1736121720000LL}}};
        host.run(bars.data(), static_cast<int>(bars.size()));
        require(host.native_state().kind == NativeLifecycleKind::Completed, host.last_error().c_str());
        if (!host.book_rows) errors += "borrowed book incomplete; ";
        if (!host.preview_rows || !host.callback_rows) errors += "closing rows not borrowed; ";
        if (!folded(host.consumer().request_core(), retention)) errors += "receipt fold lost history; ";
        if (retention == NativeEventRetention::Full) {
            const auto rows = host.native_events(0);
            require(!rows.empty(), "empty full event stream");
            EventCheck check{rows};
            if (!events(host, check)) errors += "event walk incomplete; ";
        }
    }
    require(errors.empty(), errors.c_str());
}
