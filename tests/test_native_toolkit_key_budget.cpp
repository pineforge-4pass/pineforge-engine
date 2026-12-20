#include <pineforge/native_toolkit.hpp>

#include "native_current_fixture.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace {
using namespace r4_test;
namespace tk = pineforge::native_toolkit;

template<class Book>
auto usage(const Book& book, int) -> decltype(book.storage_usage()) {
    return book.storage_usage();
}

// A tree without counters keeps at least the key and handle in every node.
template<class Key>
order_machine::storage::Usage usage(const tk::OrderBook<Key>& book, long) {
    return {book.size() * (sizeof(Key) + sizeof(no::RequestHandle)), false};
}

template<class MakeKey>
void check_keys(MakeKey key) {
    constexpr int small = 24;
    constexpr std::size_t budget = 7 * 1024;
    Host host;
    CacheDefaults policy;
    policy.order_cache_bytes = budget;
    host.set_cache_policy(policy);
    tk::OrderBook<decltype(key(0))> book(host);
    std::vector<no::RequestHandle> issued;
    host.beginning = [&](Host& base) {
        const auto request = tx(1, "same label");
        for (int count : {small, 10 * small}) {
            for (int i = static_cast<int>(issued.size()); i < count; ++i) {
                const auto order = book.submit_or_replace_outcome(key(i), request);
                REQUIRE(order.action == tk::OrderBookAction::SubmitAccepted);
                REQUIRE(!order.replace && order.handle());
                issued.push_back(*order.handle());
                REQUIRE(base.cancel(issued.back()).status == no::CancelStatus::Cancelled);
            }
            const auto kept = usage(book, 0);
            CHECK(kept.resident_bytes <= budget);
            CHECK(kept.spilled == (count > small));
            CHECK(book.size() == issued.size());
            for (int i = 0; i < count; ++i) {
                CHECK(book.contains(key(i)));
                CHECK(book.handle(key(i)) == issued[i]);
            }
            CHECK(!book.contains(key(count)));
            CHECK(!book.handle(key(count)));
        }
        const auto last = key(static_cast<int>(issued.size()) - 1);
        const auto fresh = book.submit_or_replace(last, request);
        REQUIRE(fresh && *fresh != issued.back());
        CHECK(book.handle(last) == fresh);
        CHECK(book.size() == issued.size());
        CHECK(book.cancel(last) == no::CancelStatus::Cancelled);
        issued.pop_back();
        const auto forgotten = key(static_cast<int>(issued.size()) - 1);
        book.forget(forgotten);
        issued.pop_back();
        CHECK(!book.contains(forgotten));
        CHECK(book.size() == issued.size());
        while (!issued.empty()) {
            const auto id = key(static_cast<int>(issued.size()) - 1);
            const auto ended = book.cancel_outcome(id);
            CHECK(ended.known && !ended.commanded());
            CHECK(ended.status() == no::CancelStatus::NotWorking && !ended.event_ordinal());
            issued.pop_back();
            CHECK(book.size() == issued.size());
            CHECK(!book.cancel_outcome(id).known);
            CHECK(!book.handle(id));
        }
        CHECK(book.empty());
    };
    run(host, spec("toolkit-key-budget"), {100.0});
    completed(host);
}
}  // namespace

int main() {
    r4_test::test("terminal order keys across the cache boundary", [] {
        check_keys([](int i) { return std::string("k\0", 2) + std::to_string(i); });
        check_keys([](int i) { return std::int64_t{i} - 12; });
    });
    return r4_test::failures != 0;
}
