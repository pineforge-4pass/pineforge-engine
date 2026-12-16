#pragma once

#include <pineforge/order_action.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace pineforge::internal {

// A reciprocal grid can spell the same tick as either k / scale or k * tick.
// The reciprocal test determines the grid, never how close a price may be.
inline double decimal_tick_price(double count, double tick) noexcept {
    const double inverse = 1.0 / tick;
    const double scale = std::round(inverse);
    if (scale > 0.0 && 1.0 / scale == tick)
        return count / scale;
    return count * tick;
}

struct PriceGrid {
    double tick;
    double unit = 0;
    double declared_move = 0, declared_scale = 0;
    static constexpr double band_points = 0.01;

    bool active() const noexcept { return tick > 0 && std::isfinite(tick); }
    // Use the declared price step, otherwise the host's default of one tick.
    double step() const noexcept { return unit == 0 ? tick : unit; }
    struct Counts { double scale, move; };
    Counts counts() const noexcept {
        if (declared_scale > 0) return {declared_scale, declared_move};
        if (unit == 0 && active()) {
            const order_action::SizeDecimal d(tick);
            constexpr double largest = std::numeric_limits<double>::max();
            // Positive powers are already in tick. Cap both counts at the same scale.
            const double scale = std::min<long double>(largest, std::pow(10.L, std::max(0, -d.power)));
            return {scale, std::clamp(double(d.digits), tick, std::min(1.0, tick) * largest)};
        }
        const double inverse = 1.0 / step();
        const double scale = std::round(inverse);
        return {scale > 0 && 1.0 / scale == step() ? scale : inverse, std::round(tick / step())};
    }
    double pricescale() const noexcept { return counts().scale; }
    double minmove() const noexcept { return counts().move; }

    // Division only proposes an index. Either spelling of the tick must
    // match the price exactly, even when price / step() lost its last bit.
    double exact_index(double price) const noexcept {
        if (active() && std::isfinite(price)) {
            const double k = std::round(price / tick);
            if (k * tick == price || decimal_tick_price(k, tick) == price) return k;
        }
        return std::numeric_limits<double>::quiet_NaN();
    }

    // A print at the working tick reaches the level from either direction.
    static bool reached(double price, double level, bool above) noexcept {
        return above ? price >= level : price <= level;
    }

    // Count in price steps, orienting both directions toward increasing y.
    // Compare the difference itself: subtracting the allowance from y first
    // can round a value just outside the band back onto the tick.
    double level_index(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        const double direction = above ? 1.0 : -1.0;
        const auto [scale, move] = counts();
        // Keep the book's signed endpoints and wrap the price-step product
        // once. The outermost finite price also represents an unbounded level.
        const double quotient = price / tick;
        if ((quotient >= 0x1p63 || quotient < -0x1p63)
            && (std::isfinite(quotient) || std::abs(price) == std::numeric_limits<double>::max())) {
            auto index = static_cast<std::uint64_t>(cut(quotient));
            if (above) index += price < 0 ? -1 : 1;
            return static_cast<double>(signed_count(index * static_cast<std::uint64_t>(cut(move)))) / move;
        }
        const double y = direction * price * scale;
        const double passed = std::floor(y / move);
        const double distance = y - passed * move;
        return direction * (passed + (distance > band_points / scale));
    }

    double directional(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return level_index(price, above) * tick;
    }

    // Drop fractional ticks without losing a whole tick whose price
    // divides back to just below its count. Keep the chart best intact.
    double trail_stop(double best, double offset, bool buy) const noexcept {
        const double exact = exact_index(offset);
        const double distance = active()
            ? (std::isnan(exact) ? std::trunc(offset / tick) : exact) * tick
            : offset;
        return directional(buy ? best + distance : best - distance, buy);
    }

    // Recognize an existing grid point without moving a price outside the band.
    double nearby(double price, double band) const noexcept {
        return project(price, [&](double points) {
            const double k = std::floor(points + 0.5);
            return std::abs(points - k) <= band ? decimal_tick_price(k, step()) : price;
        });
    }

private:
    // A double is cut towards zero and held at the signed 64-bit endpoints.
    static std::int64_t cut(double value) noexcept {
        if (value >= 0x1p63) return std::numeric_limits<std::int64_t>::max();
        if (value <= -0x1p63) return std::numeric_limits<std::int64_t>::min();
        return static_cast<std::int64_t>(value);
    }

    // Sums and products wrap at 64 bits. Interpret the result as signed.
    static std::int64_t signed_count(std::uint64_t bits) noexcept {
        if (bits <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
            return static_cast<std::int64_t>(bits);
        return -1 - static_cast<std::int64_t>(~bits);
    }

    template<class Projection>
    double project(double price, Projection convert) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return convert(price / step());
    }
};

} // namespace pineforge::internal
