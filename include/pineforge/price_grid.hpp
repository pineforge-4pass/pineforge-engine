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

// In ten-digit money a result takes a price on the tick as the account writes that tick,
// order_action::tick_price. Any other price goes in as it is.
inline double accounting_price(double price, double tick, double unit = 0.0) noexcept {
    if (!std::isfinite(price) || !std::isfinite(tick) || !(tick > 0.0)) return price;
    const double count = std::floor(price / tick + 0.5);
    const double written = order_action::tick_price(count, tick, unit);
    if (price == written || price == count * tick || price == decimal_tick_price(count, tick)) return written;
    return price;
}

struct PriceGrid {
    double tick;
    double unit = 0;
    double declared_move = 0, declared_scale = 0;
    // A price can lie past the range of a signed 64-bit count. Here its count wraps.
    // Without this it has no count and stays the number it is.
    bool wraps = false;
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
            // Positive powers are already in tick. A power of ten is exact up to 22 places, and
            // the product of two of them is the double next to theirs.
            double scale = 1;
            for (int places = d.decimal_places(); places > 0; places -= 22)
                scale *= order_action::money_detail::powers[static_cast<std::size_t>(std::min(places, 22))];
            // Cap both counts at the same scale.
            return {std::min(largest, scale),
                    std::clamp(double(d.digits), tick, std::min(1.0, tick) * largest)};
        }
        const double inverse = 1.0 / step();
        const double scale = std::round(inverse);
        return {scale > 0 && 1.0 / scale == step() ? scale : inverse, std::round(tick / step())};
    }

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
        if (!has_count(price)) return price / tick;
        const double move = steps_per_tick();
        return static_cast<double>(count(price, above, counter(move))) / move;
    }

    double directional(double price, bool above) const noexcept {
        if (!has_count(price)) return price;
        return level_index(price, above) * tick;
    }

    // Where the count of a price past every count wraps to. Any other price stays as it is.
    double wrapped(double price, bool above) const noexcept {
        return wraps && std::isfinite(price) && !in_range(price) ? directional(price, above) : price;
    }

    // Only a finite exit limit or stop makes the round trip through price.
    double exit_level(double price, bool above) const noexcept {
        if (!has_count(price)) return price;
        const double move = steps_per_tick();
        const auto grid = counter(move);
        const auto first = count(price, above, grid);
        const double placed = static_cast<double>(first) * step();
        return (static_cast<double>(count(placed, above, grid)) / move) * tick;
    }

    // A price a distance above or below another one, as a plain sum. Without a grid
    // the unit is one tick, and a sum of whole ticks can miss its own tick by the
    // last bit. It then names that tick, so a print written either way reaches it.
    double past(double price, double distance, bool above) const noexcept {
        const double sum = above ? price + distance : price - distance;
        if (active()) return sum;
        const PriceGrid ticks{unit};
        const double from = ticks.exact_index(price), count = ticks.exact_index(distance);
        if (std::isnan(from) || !(count >= 1)) return sum;
        const double index = above ? from + count : from - count;
        const double product = index * unit, quotient = decimal_tick_price(index, unit);
        return above ? std::min(product, quotient) : std::max(product, quotient);
    }

    // Keep the chart best and the distance intact.
    double trail_level(double best, double offset, bool buy) const noexcept {
        return past(best, offset, buy);
    }

    // A trail's stop never wraps. Inside the signed range it is counted like
    // any exit's stop. Beyond the range it stays the number it is.
    double trail_stop(double best, double offset, bool buy) const noexcept {
        const double level = trail_level(best, offset, buy);
        return in_range(level) ? exit_level(level, buy) : level;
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

    // An exit's level is counted twice, and each time it can go one tick farther out.
    bool in_range(double price) const noexcept {
        return std::abs(price) / step() + 2 * steps_per_tick() < 0x1p63;
    }
    bool has_count(double price) const noexcept {
        return active() && std::isfinite(price) && (wraps || in_range(price));
    }

    // What counting takes of the grid, worked out once for every price of a question.
    struct Counter {
        double move, step, band; // of a tick in steps of the scale, one such step, the allowance
        std::uint64_t units;     // the price steps in a tick, wrapped at 64 bits
    };
    Counter counter(double steps) const noexcept {
        const auto grid = counts();
        return {grid.move, 1.0 / grid.scale, band_points / grid.scale,
                static_cast<std::uint64_t>(steps < 0x1p64 ? steps : std::fmod(steps, 0x1p64))};
    }

    // Cut toward zero, then go one tick farther from zero for a level that
    // a rising price reaches. A level within the allowance of a tick stays on
    // it. So a level below zero has the count of its size, with the sign turned.
    // The upper endpoint rounds to 2^63 as a double, so check the quotient
    // before casting. That double is the largest count on its own tick and
    // takes no step.
    std::uint64_t ticks(double price, bool above, const Counter& grid) const noexcept {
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
        const double y = price / grid.step;
        double k = static_cast<double>(whole) * grid.move;
        // From the falling side the last tick passed is the upper one.
        if (direction * (y - k) < 0) {
            k -= direction * grid.move;
            index -= direction;
        }
        // Subtracting the allowance first can lose the deciding bit.
        if (direction * (y - k) > grid.band) index += direction;
        return index;
    }

    std::int64_t count(double price, bool above, const Counter& grid) const noexcept {
        return signed_count(ticks(price, above, grid) * grid.units);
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
