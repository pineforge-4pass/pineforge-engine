// Instrument the machine and link translation units before the static archive.
#include "../src/source/order_link_run.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static std::uint64_t bytes(const OrderLink& link) {
        // A zero-length allocation returns the next offset without advancing it.
        return link.run_->order_pool->allocate(0);
    }
    static std::size_t pairs(const OrderLink& link) { return link.run_->pending_children.size(); }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using Rows = std::vector<order_machine::Order>;

// On the ELF C++ ABI the first word of a nonvirtual member pointer is
// the function address. Count iterator and indexed reads, including inlined loops.
template<class Method>
void* address(Method method) {
    void* code;
    static_assert(sizeof method >= sizeof code);
    std::memcpy(&code, &method, sizeof code);
    return code;
}
void* read_order = address(&Rows::const_iterator::operator*);
void* edit_order = address(&Rows::iterator::operator*);
void* edit_pointer = address(&Rows::iterator::operator->);
using Indexed = Rows::const_reference (Rows::*)(Rows::size_type) const;
void* read_index = address(static_cast<Indexed>(&Rows::operator[]));
std::uint64_t visits;
bool counting;

enum class Cover { None, Fixed, Relative };

struct Host final : source::PineStrategyHost {
    explicit Host(Cover kind) : cover(kind) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000'000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }
    void on_source_bar(const Bar&) override {
        if (seen) check_pool();
        if (!seen++) {
            strategy_order("open", true, 1);
            return;
        }
        held &= live_position_size() == 1;
        strategy_order("wait" + std::to_string(seen), true, 1, 10);
        constexpr auto absent = std::numeric_limits<double>::quiet_NaN();
        if (seen == 2 && cover == Cover::Fixed) strategy_exit("cap", "open", 150, absent);
        if (seen == 2 && cover == Cover::Relative)
            strategy_exit("cap", "", absent, absent, absent, absent, absent, absent, {}, absent, {}, 200);
    }
    void check_pool() {
        // Two geometrically grown ticket indexes and one short journal
        // definition per submission. Check every prefix, including resizes.
        bytes = source::OrderLinkTest::bytes(link_);
        const auto limit = 2048ULL * seen;
        if (bounded && bytes > limit) {
            std::cerr << "FAIL order pool after " << seen << " submissions: "
                      << bytes << '/' << limit << " bytes\n";
            bounded = false;
        }
    }
    std::size_t pairs() const { return source::OrderLinkTest::pairs(link_); }
    const Cover cover;
    int seen = 0;
    bool held = true;
    bool bounded = true;
    std::uint64_t bytes = 0;
};

struct Digest {
    std::uint64_t hash = 14695981039346656037ULL;
    template<class T> void add(const T& value) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
        for (std::size_t i = 0; i < sizeof value; ++i)
            hash = (hash ^ bytes[i]) * 1099511628211ULL;
    }
    void add(const std::string& s) {
        add(s.size());
        for (char c : s) add(c);
    }
    void trade(const Trade& t) {
        add(t.entry_time); add(t.exit_time); add(t.entry_price); add(t.exit_price);
        add(t.qty); add(t.pnl); add(t.pnl_pct); add(t.is_long); add(t.entry_bar_index);
        add(t.exit_bar_index); add(t.entry_id); add(t.exit_id); add(t.entry_comment);
        add(t.exit_comment); add(t.exit_from_bracket); add(t.max_runup); add(t.max_drawdown);
        add(t.commission); add(t.entry_incarnation); add(t.open_at_end); add(t.close_cause);
    }
};

bool measure(int n, Cover cover = Cover::None) {
    std::vector<Bar> bars(n + 1);
    for (int i = 0; i <= n; ++i)
        bars[i] = {100, 102, 99, 101, 1, 86400000LL + 60000LL * i};
    Host host(cover);
    visits = 0;
    counting = true;
    host.run(bars.data(), n + 1, "1", "1");
    counting = false;
    host.check_pool();
    Digest digest;
    // The open lot is marked in the report. A mark is not an exit fill.
    const int reported = host.report_trade_count();
    digest.add(reported);
    for (int i = 0; i < reported; ++i) digest.trade(host.get_report_trade(i));
    const auto pending = host.pending_order_count();
    const int expected = n + (cover != Cover::None);
    const std::size_t expected_pairs = cover == Cover::Relative ? n : 0;
    const bool marked = reported == 1 && host.get_report_trade(0).open_at_end;
    if (!host.held || host.seen != n + 1 || pending != expected || host.trade_count() != 0 || !marked
        || host.pairs() != expected_pairs || !host.last_error().empty() || !visits || !host.bytes) {
        std::cerr << "NOT COMPARED: held " << host.held << "/1 callbacks " << host.seen << '/'
                  << n + 1 << " pending " << pending << '/' << expected << " trades "
                  << reported << "/1 marked " << marked << "/1 closed " << host.trade_count()
                  << "/0 pairs " << host.pairs() << '/' << expected_pairs
                  << " visits " << visits << "/>0 bytes " << host.bytes
                  << "/>0 error '" << host.last_error() << "'/empty\n";
        return false;
    }
    std::cout << "bars=" << n << " pending=" << pending << " visits=" << visits
              << " visits_per_bar=" << static_cast<double>(visits) / n
              << " pool_bytes=" << host.bytes << " pairs=" << host.pairs()
              << " trades=" << reported << " digest=" << digest.hash
              << " error=" << host.last_error() << '\n';
    if (visits > 32ULL * n) {
        std::cerr << "FAIL order visits " << visits << '/' << 32ULL * n << '\n';
        return false;
    }
    return host.bounded;
}
}  // namespace

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_enter(void* function, void*) {
    if (counting && (function == read_order || function == edit_order
                     || function == edit_pointer || function == read_index)) ++visits;
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_exit(void*, void*) {}

int main() {
    const bool small = measure(2500);
    const bool large = measure(5000);
    const bool fixed = measure(256, Cover::Fixed);
    const bool relative = measure(256, Cover::Relative);
    return small && large && fixed && relative ? 0 : 1;
}
