// What a turn asks about the kind of an order stands in the order's row, one bit
// for each question (native_order::order_trait). The bits follow from the request
// alone, so a row has them from the call on that wrote its definition, and new ones
// when another request takes its place. The file of the waiting book doesn't keep
// them. A row that comes back from there gets them anew.
//
// The bits of each request are written out by hand below, from the words beside
// each bit in <pineforge/native_order.hpp>.
//
// Source-free: this TU runs in the kernel-only profile.
#include <pineforge/native_order.hpp>

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace {
namespace no = pineforge::native_order;
namespace trait = no::order_trait;

int failures = 0;

struct Case {
    const char* name;
    no::Request request;
    unsigned bits;
};

no::Request order(no::OrderIntent intent, no::Trigger trigger = no::Market{}) {
    no::Request request{std::move(intent), "", ""};
    request.trigger = std::move(trigger);
    return request;
}

std::vector<Case> cases() {
    const no::Transact buy{1.0};
    const no::Reduce units{no::ExplicitUnits{1.0}}, half{no::ScopeFraction{0.5}};
    no::Sized money;
    money.basis = no::CashValue{100.0};
    no::Trail trail;
    trail.offset = 1.0;
    return {
        {"a trade at market", order(buy), 0},
        {"a trade at a limit", order(buy, no::Limit{50.0}), trait::limited},
        {"a trade at a limit that slips", order(buy, no::Limit{50.0, true}), 0},
        {"a trade at a stop", order(buy, no::Stop{50.0}), 0},
        {"a trade at a stop-limit", order(buy, no::StopLimit{50.0, 51.0}), trait::limited},
        {"a trade with a trail only closes", order(buy, trail), trait::closes},
        {"a turn to a target", order(no::ReverseTo{2.0}), trait::sized_at_fill},
        {"a trade for money", order(money), trait::sized_at_fill},
        {"a trade the program sizes",
         order(no::HostSized{no::HostSizedKind::Open, no::Side::Long}),
         trait::sized_at_fill | trait::cut_at_turn},
        {"a close the program sizes", order(no::HostSized{no::HostSizedKind::Close, std::nullopt}),
         trait::closes | trait::sized_at_fill | trait::cut_at_turn},
        {"a close of everything at market", order(no::Flatten{}), trait::closes},
        {"a close of everything at a limit", order(no::Flatten{}, no::Limit{50.0}),
         trait::closes | trait::limited},
        {"a close of a unit at market", order(units), trait::closes | trait::names_cut},
        {"a close of a unit at a stop", order(units, no::Stop{50.0}),
         trait::closes | trait::names_cut},
        {"a close of half at a stop", order(half, no::Stop{50.0}),
         trait::closes | trait::sized_at_fill},
        {"a close of half at a stop-limit", order(half, no::StopLimit{50.0, 51.0}),
         trait::closes | trait::sized_at_fill | trait::limited},
    };
}

struct Book {
    no::RunIdentity run{"order-traits", 1};
    no::WorkingRequestCore core{run};
    std::uint64_t incarnation = 1, ordinal = 1;

    no::RequestHandle send(const no::Request& request,
                           no::RequestOrigin origin = no::RequestOrigin::Host) {
        const auto sent = core.apply_submit(request, {}, incarnation, ordinal, origin).result;
        if (sent.status != no::SubmitStatus::Accepted) {
            ++failures;
            std::fprintf(stderr, "order %llu was refused\n", static_cast<unsigned long long>(incarnation));
        }
        ++ordinal;
        return {run, incarnation++};
    }
    no::RequestHandle send_again(const no::RequestHandle& before, const no::Request& request) {
        const auto sent = core.replace(before, request, 0, incarnation, ordinal);
        if (sent.status == no::ReplaceStatus::Replaced) return *sent.successor;
        ++failures;
        std::fprintf(stderr, "order %llu was not replaced\n",
                     static_cast<unsigned long long>(before.incarnation));
        return before;
    }
    void expect(const char* what, const char* name, const no::RequestHandle& handle, unsigned bits) {
        const auto* row = core.find_live(handle);
        const unsigned found = row ? row->traits : 256u;
        if (found == bits) return;
        ++failures;
        std::fprintf(stderr, "%s, %s: the row has %u instead of %u\n", what, name, found, bits);
    }
};

// Its first call, and a replace of the order before it in the list.
void written_with_the_call() {
    Book book;
    no::RequestHandle before;
    for (const auto& c : cases()) {
        book.expect("sent", c.name, book.send(c.request), c.bits);
        before = before.incarnation ? book.send_again(before, c.request) : book.send(c.request);
        book.expect("in the place of another", c.name, before, c.bits);
    }
}

// Two that need more than a request: a child of another order, and the engine's own sale.
void written_with_their_owner() {
    Book book;
    const auto parent = book.send(order(no::Transact{1.0}));
    auto child = order(no::Reduce{no::OwnerOpenedUnits{}}, no::Limit{50.0});
    child.owner = no::WaitForApplied{parent};
    book.expect("sent", "a target of its parent", book.send(child),
                trait::closes | trait::cut_at_turn | trait::limited);
    book.expect("sent", "a sale for missing margin",
                book.send(order(no::Flatten{}), no::RequestOrigin::KernelLiquidation),
                trait::closes | trait::margin_sale);
}

// The book keeps its first 4,096 rows in memory. The newest ones behind them wait in
// a file, all but the last, and a look at one of them reads it from there.
void written_again_from_the_file() {
    Book book;
    for (int i = 0; i != 4096; ++i) book.send(order(no::Transact{1.0}, no::Stop{50.0}));
    std::vector<no::RequestHandle> sent;
    for (const auto& c : cases()) sent.push_back(book.send(c.request));
    book.send(order(no::Transact{1.0}));
    if (!book.core.book_spilled()) {
        ++failures;
        std::fprintf(stderr, "no row went to the file\n");
    }
    std::size_t i = 0;
    for (const auto& c : cases()) book.expect("read from the file", c.name, sent[i++], c.bits);
}

} // namespace

int main() {
    written_with_the_call();
    written_with_their_owner();
    written_again_from_the_file();
    if (failures) std::fprintf(stderr, "%d failures\n", failures);
    return failures ? 1 : 0;
}
