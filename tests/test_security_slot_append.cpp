#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>

using namespace pineforge;

namespace {

constexpr std::int64_t minute = 60'000;

Bar flat(int at) {
    const double price = 100 + at;
    return {price, price, price, price, 1, at * minute};
}

struct Host final : source::PineStrategyHost {
    bool saw_first_delivery = false;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "20", input_tf_, /*lookahead_on=*/true, false);
    }

    void evaluate_security(int id, const Bar& bar, bool) override {
        if (bar.timestamp != 80 * minute || saw_first_delivery) return;
        saw_first_delivery = true;
        // Kept; no TradingView reading (probe row :1)
        assert(bar.close == 190 && bar.volume == 3);
        assert(current_request_delivery(id).requested_slot == 1);
        // General path: count inputs in the requested bucket, even before its first delivery.
        // expectation corrected: 1 -> 3, because 01:20, 01:25 and 01:30 all contributed.
        assert(security_eval_states_.front().current_sub_bar_count == 3);
        assert(security_series_slot_is_new(id));
    }

    void on_source_bar(const Bar&) override {}
};
}  // namespace

int main() {
    // The 01:20 native row is missing. The 01:15 chart bar already fed
    // 01:20 and 01:25 before 01:30 selects this bucket for the first time.
    Host host;
    const Bar chart[] = {flat(60), flat(75), flat(90), flat(105)};
    const Bar native[] = {flat(60), flat(100)};
    const Bar fine[] = {flat(60), flat(65), flat(70), flat(75), flat(80), flat(85),
                        flat(90), flat(95), flat(100), flat(105), flat(110), flat(115)};
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    assert(host.set_native_security_feed("20", native, 2));
    assert(host.set_aux_security_feed(fine, 12, "5"));
    host.run(chart, 4, "15", "15");
    assert(host.last_error().empty());
    assert(host.saw_first_delivery);
}
