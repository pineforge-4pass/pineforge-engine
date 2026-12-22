#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

// Like the offset test, read the actual extent. This is a borrowed span of
// caller bars, not an allocation by the feed or a pair of offset arrays.
struct Chart { friend auto member(Chart); };
template<auto Field>
struct Access { friend auto member(Chart) { return Field; } };
template struct Access<&AuxFinerFeed::chart_>;

struct Host final : source::PineStrategyHost {
    int calls = 0;
    const Bar* input = nullptr;
    std::size_t count = 0;
    std::uint64_t digest = 0;
    bool first_slice = false;

    const AuxFinerFeed& feed() const { return *aux_security_finer_feed_; }
    std::size_t retained() const { return scheduler_.retained_input().size(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1", input_tf_, false, false);
    }
    void on_source_bar(const Bar&) override {
        ++calls;
        const auto& chart = feed().*member(Chart{});
        input = chart.bars;
        count = chart.count;
        digest = feed().digest();
        std::size_t begin = 0, end = 0;
        first_slice = feed().slice(0, begin, end) && begin == 0 && end == 4;
        // A normal last bar already clears the ranges. End this batch while
        // the finer feed still has a chart and a live lookup cursor.
        request_abort();
    }
};

Bar minute(int i) {
    return {10, 11, 9, 10, 1, 1'704'067'200'000LL + i * 60'000LL};
}

bool measure(int n, std::size_t& bytes) {
    std::vector<Bar> chart;
    chart.reserve(n);
    for (int i = 0; i < n; ++i) chart.push_back(minute(4 * i));
    // Only the first chart bar runs. Keep both installed feeds fixed.
    const Bar coarse[] = {minute(0), minute(2)};
    const Bar fine[] = {minute(0), minute(1), minute(2), minute(3)};
    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.configure_pine_strategy(source::PineStrategyConfig{});
    if (!host.set_aux_security_feed(coarse, 2, "2")
        || !host.set_aux_security_finer_feed(fine, 4, "1")) {
        std::cerr << "NOT COMPARED chart " << n << " expected both feeds, got "
                  << host.last_error() << '\n';
        return false;
    }
    host.run(chart.data(), n, "4", "4");
    if (host.calls != 1 || host.last_run_status() != 1 || !host.last_error().empty()
        || host.input != chart.data() || host.count != chart.size() || !host.first_slice
        || host.retained() || host.feed().digest() != host.digest) {
        std::cerr << "NOT COMPARED chart " << n << " callbacks " << host.calls << "/1 status "
                  << host.last_run_status() << "/1 error '" << host.last_error() << "'/'' input "
                  << (host.input == chart.data()) << "/1 count " << host.count << '/' << n
                  << " first slice " << host.first_slice << "/1 scheduler " << host.retained()
                  << "/0 digest " << host.feed().digest() << '/' << host.digest << '\n';
        return false;
    }
    const auto& held = host.feed().*member(Chart{});
    bytes = held.count * sizeof(Bar);
    std::size_t begin = 0, end = 0;
    const bool readable = host.feed().slice(0, begin, end);
    if (held.bars != (bytes ? chart.data() : nullptr) || readable != (bytes != 0)) {
        std::cerr << "NOT COMPARED chart " << n << " span " << held.count << " bars, pointer "
                  << (held.bars != nullptr) << " and slice " << readable << " expected "
                  << (bytes != 0) << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    constexpr int n = 262144;
    std::size_t a = 0, b = 0;
    if (!measure(n, a) || !measure(2 * n, b)) return 2;
    const bool released = !a && !b;
    std::cout << "borrowed chart N=" << n << " bytes=" << a << " 2N=" << 2 * n << " bytes=" << b
              << (released ? " PASS" : a && b == 2 * a ? " FAIL doubled" : " FAIL") << '\n';
    return released ? 0 : 1;
}
