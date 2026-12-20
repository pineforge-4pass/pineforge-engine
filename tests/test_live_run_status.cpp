#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>
#include <cstdio>
using namespace pineforge;
namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
Bar flat_bar(double p, int64_t ts) { return Bar{p, p, p, p, 1.0, ts}; }
class NoopStrategy final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {}
};
}
int main() {
    // expectation corrected: 7 -> 8, because the native callback table lost two slots.
    // expectation corrected: 9 -> 10, because ABI 10 (2.0.0) requires a rebuild for the order
    // machine, the native margin notice and the pending order mirror (include/pineforge/pineforge.h:109).
    CHECK(PF_ABI_VERSION == 10);
    NoopStrategy s;
    CHECK(s.last_run_status() == 0);
    const Bar bars[] = {flat_bar(100.0, 0), flat_bar(101.0, 60'000)};
    s.run(bars, 2);
    CHECK(s.last_error().empty());
    CHECK(s.last_run_status() == 0);
    return failures == 0 ? 0 : 1;
}
