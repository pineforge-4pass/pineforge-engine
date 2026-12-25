// SPDX-License-Identifier: Apache-2.0
// Changes its position at every fourth bar. From bar TEST_KEEP_FROM on it also
// adds TEST_KEEP_BYTES to a list of its own at every bar. When no memory is left
// for that, TEST_MEMORY_END says what it does: it "throws", it "ends" in code
// that may not throw, or it "goes on" and gives TEST_LEAVE_BYTES back. Built as
// a native module, and as a converted Pine strategy.
// A test can also set these:
// TEST_KEEP_UNTIL: the list doesn't grow any more from this bar on.
// TEST_WRITE_AGAIN: it writes into every item of the list again at every bar.
// TEST_KEEP_MATRICES: beside the list so many matrices of 250 x 250 at every bar.
// TEST_KEEP_ROW: at the first of these bars one row of numbers with so many bytes.
#if TEST_PINE_MODULE
#include <pineforge/source/pine_strategy_host.hpp>
#else
#include <pineforge/native_module.hpp>
#endif
#include <pineforge/matrix.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::string given(const char* name) {
    const char* value = std::getenv(name);
    if (!value) throw std::invalid_argument(std::string("the test did not set ") + name);
    return value;
}

class KeptMemory {
    using Block = std::array<char, 112>; // small, so that nothing is left at the end
    static std::size_t blocks(const char* name) { return std::stoull(given(name)) / sizeof(Block); }
    static std::size_t number(const char* name) {
        const char* value = std::getenv(name);
        return value ? std::stoull(value) : 0;
    }

    std::list<Block> list_;
    std::vector<pineforge::NumericMatrix> matrices_;
    std::vector<double> row_;
    const std::int64_t from_ = std::stoll(given("TEST_KEEP_FROM"));
    const std::size_t more_ = blocks("TEST_KEEP_BYTES"), leave_ = blocks("TEST_LEAVE_BYTES");
    const std::string end_ = given("TEST_MEMORY_END");
    const std::size_t until_ = number("TEST_KEEP_UNTIL"), squares_ = number("TEST_KEEP_MATRICES"),
                      numbers_ = number("TEST_KEEP_ROW") / sizeof(double);
    const bool again_ = number("TEST_WRITE_AGAIN") != 0;

    void add() { for (std::size_t n = 0; n < more_; ++n) list_.emplace_back(); }
    void add_without_throwing() noexcept { add(); }

public:
    void grow(std::int64_t bar) {
        if (bar < from_) return;
        if (again_)
            for (auto& block : list_) ++block.front();
        while (row_.size() < numbers_) row_.push_back(static_cast<double>(row_.size()));
        if (until_ && bar >= static_cast<std::int64_t>(until_)) return;
        for (std::size_t n = 0; n < squares_; ++n) matrices_.push_back(pineforge::NumericMatrix::new_(250, 250, 1));
        if (end_ == "ends") return add_without_throwing();
        try {
            add();
        } catch (const std::bad_alloc&) {
            if (end_ != "goes on") throw;
            for (std::size_t n = std::min(leave_, list_.size()); n; --n) list_.pop_back();
        }
    }
};

#if TEST_PINE_MODULE
class LiveLimitStrategy final : public pineforge::source::PineStrategyHost {
    KeptMemory kept_;

public:
    LiveLimitStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.default_qty_value = 1;
        configure_pine_strategy(config);
    }
    void on_source_bar(const pineforge::Bar&) override {
        const auto bar = pine_bar_index();
        kept_.grow(bar);
        if (bar % 4 == 0) strategy_entry("turn", bar % 8 == 0);
    }
};
#else
class LiveLimitStrategy : public pineforge::NativeStrategyHost {
    KeptMemory kept_;
    std::int64_t bars_ = 0;

    void on_native_run_begin() override { bars_ = 0; }
    void on_native_bar(const pineforge::Bar& bar, const pineforge::NativeDecisionContext&) override {
        kept_.grow(bars_);
        if (bars_ % 4 == 0) {
            const double units = bars_ ? 2.0 : 1.0;
            submit_market({pineforge::order_action::Transact{bars_ % 8 == 0 ? units : -units}, "turn", ""});
        }
        ++bars_;
        update_equity_extremes();
        record_equity_point(bar.timestamp);
    }
};
#endif

} // namespace

#if TEST_PINE_MODULE
extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new LiveLimitStrategy);
}
PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}
PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}
PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}
} // extern "C"
#else
PINEFORGE_EXPORT_NATIVE_STRATEGY(LiveLimitStrategy);
#endif
