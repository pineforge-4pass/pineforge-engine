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
            const double scale = std::min<long double>(largest, std::pow(10.L, d.decimal_places()));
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

    double level_index(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        const double move = steps_per_tick();
        return static_cast<double>(count(price, above, counts(), move)) / move;
    }

    double directional(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        return level_index(price, above) * tick;
    }

    // Only a finite exit limit or stop makes the round trip through price.
    double exit_level(double price, bool above) const noexcept {
        if (!active() || !std::isfinite(price)) return price;
        const auto grid = counts();
        const double move = steps_per_tick();
        const auto first = count(price, above, grid, move);
        const double placed = static_cast<double>(first) * step();
        return (static_cast<double>(count(placed, above, grid, move)) / move) * tick;
    }

    // Drop fractional ticks without losing a whole tick whose price
    // divides back to just below its count. Keep the chart best intact.
    double trail_level(double best, double offset, bool buy) const noexcept {
        const double exact = exact_index(offset);
        const double distance = active()
            ? (std::isnan(exact) ? std::trunc(offset / tick) : exact) * tick
            : offset;
        return buy ? best + distance : best - distance;
    }

    // A trail's stop doesn't wrap. Inside the signed range it is counted like
    // any exit's stop, and each of the two counts can go one tick farther out.
    // Beyond the range it stays the number it is.
    double trail_stop(double best, double offset, bool buy) const noexcept {
        const double level = trail_level(best, offset, buy);
        return std::abs(level) / step() + 2 * steps_per_tick() < 0x1p63
            ? exit_level(level, buy) : level;
    }

    // Recognize an existing grid point without moving a price outside the band.
    double nearby(double price, double band) const noexcept {
        return project(price, [&](double points) {
            const double k = std::floor(points + 0.5);
            return std::abs(points - k) <= band ? decimal_tick_price(k, step()) : price;
        });
    }

private:
    // Inferred decimals set the allowance, but only the host can declare
    // a price step smaller than a tick for the whole-number product.
    double steps_per_tick() const noexcept { return std::round(tick / step()); }

    // Cut toward zero, then go one tick farther from zero for a level that
    // a rising price reaches. A level within the allowance of a tick stays on
    // it. So a level below zero has the count of its size, with the sign turned.
    // The upper endpoint rounds to 2^63 as a double, so check the quotient
    // before casting. That double is the largest count on its own tick and
    // takes no step.
    std::uint64_t ticks(double price, bool above, Counts grid) const noexcept {
        const double quotient = price / tick;
        if (quotient >= 0x1p63)
            return std::uint64_t(std::numeric_limits<std::int64_t>::max())
                + (above && quotient > 0x1p63);
        if (quotient < -0x1p63)
            return std::uint64_t(std::numeric_limits<std::int64_t>::min()) - above;
        if (quotient < 0 && quotient > -0x1p63) return 0 - ticks(-price, above, grid);

        const auto whole = static_cast<std::int64_t>(quotient);
        auto index = static_cast<std::uint64_t>(whole);
        const int direction = above ? 1 : -1;
        const double y = price / (1.0 / grid.scale);
        double k = static_cast<double>(whole) * grid.move;
        // From the falling side the last tick passed is the upper one.
        if (direction * (y - k) < 0) {
            k -= direction * grid.move;
            index -= direction;
        }
        // Subtracting the allowance first can lose the deciding bit.
        if (direction * (y - k) > band_points / grid.scale) index += direction;
        return index;
    }

    std::int64_t count(double price, bool above, Counts grid, double move) const noexcept {
        const auto units = static_cast<std::uint64_t>(std::fmod(move, 0x1p64));
        return signed_count(ticks(price, above, grid) * units);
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
