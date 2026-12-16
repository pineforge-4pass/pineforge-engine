#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace orders = pineforge::native_order;

namespace {

constexpr std::int64_t start_ms = 1704067200000LL;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

enum class Crossing { Beyond, Touch, GapOpen, MinuteClose, ScriptClose };

class StopHost final : public source::PineStrategyHost {
public:
    StopHost(bool long_side, int pyramid, double percent, bool reissue = false)
        : long_side_(long_side), reissue_(reissue) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(percent == 0.0 ? QtyType::FIXED : QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = percent == 0.0 ? 1.0 : percent;
        config.pyramiding = pyramid;
        configure_pine_strategy(config);
        qty_step_ = 0.0001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 1 || (reissue_ && pine_bar_index() == 2)) {
            assert(pending_order_count() == 0);
            assert(executed == 0);
            strategy_entry("Entry", long_side_, absent, long_side_ ? 101.0 : 99.0);
            link_.standing_orders([&](const auto& order) {
                assert(order.id == "Entry" && order.buy == long_side_);
                assert(order.stop == (long_side_ ? 101.0 : 99.0));
                assert(order.units > 0 && order.place > last_place);
                last_place = order.place;
                ++accepted;
                return true;
            });
        }
    }

    void on_native_applied_event(const orders::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "Entry") return;
        assert(fill.handle().incarnation == last_place);
        ++executed;
        price = fill.resolved_price;
        timestamp = fill.effective_time_ms();
    }

    int accepted = 0, executed = 0;
    std::uint64_t last_place = 0;
    double price = absent;
    std::int64_t timestamp = 0;

private:
    bool long_side_;
    bool reissue_;
};

struct Tape {
    std::vector<Bar> bars;
    std::vector<TradeTick> ticks;
    // derived from rule 13: a gap through the stop reaches it on the first print of minute 10.
    std::int64_t activation_time = start_ms + 10 * 60000 + 1;
};

Tape tape(bool long_side, Crossing crossing) {
    Tape result;
    std::uint64_t sequence = 0;
    const double direction = long_side ? 1.0 : -1.0;
    const double level = 100.0 + direction;
    const double beyond = crossing == Crossing::Touch ? level : 100.0 + direction * 1.5;
    const int trigger_minute = crossing == Crossing::GapOpen ? 10
        : crossing == Crossing::ScriptClose ? 14 : 11;
    for (int minute = 0; minute < 20; ++minute) {
        const std::int64_t opening = start_ms + minute * 60000;
        std::array<double, 3> prices{100.0, 100.0, 100.0};
        if (minute > trigger_minute || (minute == trigger_minute && crossing == Crossing::GapOpen)) {
            prices.fill(beyond);
        } else if (minute == trigger_minute) {
            // expectation corrected: crossing print -> minute 15, because the range waits for calculation.
            // derived from rule 13: after an open at 100 the [10, 15) bar's closing walk takes the stop.
            result.activation_time = start_ms + 15 * 60000;
            prices[2] = beyond;
            if (crossing != Crossing::MinuteClose && crossing != Crossing::ScriptClose) {
                prices[1] = beyond;
            }
        }
        result.bars.push_back({prices[0], *std::max_element(prices.begin(), prices.end()),
            *std::min_element(prices.begin(), prices.end()), prices[2], 3.0, opening});
        if (minute < 5) continue;
        const std::array<std::int64_t, 3> offsets{1, 15000, 59999};
        for (std::size_t index = 0; index < prices.size(); ++index) {
            result.ticks.push_back({opening + offsets[index], ++sequence, prices[index], 1.0});
        }
    }
    return result;
}

void drive(StopHost& host, const Tape& data, bool ticks) {
    if (!ticks) {
        host.run(data.bars.data(), static_cast<int>(data.bars.size()), "1", "5", false, 4,
                 MagnifierDistribution::ENDPOINTS);
    } else {
        assert(host.stream_begin(data.bars.data(), 5, "1", "5"));
        for (const auto& tick : data.ticks) {
            assert(host.stream_push_tick(tick));
            if (host.accepted == 1) {
                // derived from rule 13: the stop stays pending until the opening or closing round takes it.
                assert(host.pending_order_count() == (tick.timestamp < data.activation_time));
            }
        }
        assert(host.stream_advance_time(start_ms + 20 * 60000));
    }
    assert(host.last_error().empty());
}

void matrix() {
    int rows = 0;
    for (double percent : {0.0, 50.0, 100.0}) {
        for (int pyramid : {0, 1}) {
            for (bool long_side : {true, false}) {
                for (Crossing crossing : {Crossing::Beyond, Crossing::Touch, Crossing::GapOpen,
                                          Crossing::MinuteClose, Crossing::ScriptClose}) {
                    const auto data = tape(long_side, crossing);
                    StopHost batch(long_side, pyramid, percent);
                    StopHost stream(long_side, pyramid, percent);
                    drive(batch, data, false);
                    drive(stream, data, true);
                    if (percent == 100.0 && !long_side) {
                        assert(batch.accepted == 0 && stream.accepted == 0);
                        assert(batch.executed == 0 && stream.executed == 0);
                        ++rows;
                        continue;
                    }
                    assert(batch.accepted == 1 && stream.accepted == 1);
                    const double level = long_side ? 101.0 : 99.0;
                    const double print = crossing == Crossing::Touch ? level
                        : (long_side ? 101.5 : 98.5);
                    const bool refusal = percent == 100.0 && crossing != Crossing::Touch;
                    if (refusal) {
                        assert(stream.executed == 0);
                        assert(stream.physical_position().signed_units == 0.0);
                        assert(stream.pending_order_count() == 0);
                    } else {
                        assert(stream.executed == 1);
                        assert(std::abs(stream.price - print) < 1e-9);
                        assert(stream.timestamp == data.activation_time);
                        assert(stream.physical_position().signed_units != 0.0);
                    }
                    assert(batch.executed == !(refusal && crossing == Crossing::GapOpen));
                    assert(batch.pending_order_count() == 0);
                    if (batch.executed)
                        assert(std::abs(batch.price - (crossing == Crossing::GapOpen ? print : level)) < 1e-9);
                    ++rows;
                }
            }
        }
    }
    std::printf("LV-D8 stop lifecycle: %d ENDPOINTS/tick rows passed\n", rows);
}

void reissue_after_terminal_refusal() {
    StopHost host(true, 0, 100.0, true);
    drive(host, tape(true, Crossing::Beyond), true);
    assert(host.accepted == 2);
}

}

int main() {
    matrix();
    reissue_after_terminal_refusal();
}
